#pragma once

// A simulated bottleneck that the congestion controller tests share (NET-PATH; docs/design/network-foundation.md#bbr
// and #prague): flows of one controller each, with its delivery rate sampler and pacer, driven as a connection drives
// them, over a link of a rate, a drop-tail buffer and a step-marking queue that one flow owns or several share, each
// flow with its own propagation delay and random loss, sending bulk data or a media source's frames (#scream), its
// packets' receive times reported as QUIC receive timestamps would report them (#gcc) unless turned off, and padding
// when the controller's bandwidth probe wants bytes the source has not written (CongestionController::probe_bytes),
// its sender woken at exact times or, as an event loop on a coarse timer, once a host turn, and its ACKs queued on a
// loaded return path that then drains (compressed ACKs) or, as two-way traffic, behind the reverse flow's data in that
// flow's bottleneck, which may echo what this one delivers, or whose data a real run's recorded upload replays.

#include <crd/net/congestion.hpp>

#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <memory>

namespace crd::net::testing
{
inline constexpr u64 kBottleneckSecond = kNanosPerSecond;
inline constexpr u64 kBottleneckMss = 1200U;
inline constexpr u64 kInfiniteData = ~u64{0};

// A FIFO bottleneck of `rate` bytes per second with a `buffer` byte drop-tail queue. With `ce_queue` set, a
// step-marking AQM: CE on every packet that finds more than that many bytes queued (L4S's step, RFC 9332's 1 ms; a
// classic one's deeper), and the packets of every flow through it are ECN-capable, their feedback reaching on_ecn().
// One datagram of a recorded upload (quic_interop.py --record): when it reached the bottleneck, in microseconds from
// the run's first datagram, and its bytes.
struct RecordedSend
{
    u64 at_us = 0U;
    u64 bytes = 0U;
};

struct Link
{
    u64 rate = 0U;
    u64 buffer = 0U;
    u64 ce_queue = 0U;
    u64 ce_ramp = 0U; // 0: a step; else CE with a probability rising from 0 at ce_queue to 1 this many bytes above it
    u64 free_ns = 0U; // when the last queued packet has left

    [[nodiscard]] u64 queue_bytes(u64 now_ns) const
    {
        return (free_ns > now_ns) ? (free_ns - now_ns) * rate / kBottleneckSecond : 0U;
    }
};

// A sender with one controller, its sampler and pacer, over a link it owns or shares, `one_way` propagation each way,
// with every packet acknowledged at once by its own ACK frame. A dropped packet is declared lost when the ACK of the
// next packet arrives (or a probe timeout after the last), as RFC 9002's packet threshold would within a few packets.
class Flow
{
public:
    // A coupled policy's controller joins `coupling` (one multipath connection's paths), which outlives the flow.
    explicit Flow(const CongestionPolicy& policy, u64 rate, u64 one_way_ns, u64 buffer, u64 entropy = 7U,
                  CongestionCoupling* coupling = nullptr)
        : m_own{rate, buffer}, m_link(&m_own), m_one_way_ns(one_way_ns), m_coupling(coupling)
    {
        ctl = make_congestion(policy, kBottleneckMss, nullptr, m_slot, delivery, entropy, coupling);
        REQUIRE(ctl != nullptr);
    }
    // A flow through `link`, which outlives it and which other flows may share (run_flows).
    Flow(const CongestionPolicy& policy, Link& link, u64 one_way_ns, u64 entropy = 7U,
         CongestionCoupling* coupling = nullptr)
        : m_link(&link), m_one_way_ns(one_way_ns), m_coupling(coupling)
    {
        ctl = make_congestion(policy, kBottleneckMss, nullptr, m_slot, delivery, entropy, coupling);
        REQUIRE(ctl != nullptr);
    }
    ~Flow() { ctl->~CongestionController(); }
    Flow(const Flow&) = delete;
    Flow& operator=(const Flow&) = delete;

    // Replaces the controller live, as QuicConnection::set_congestion does.
    void swap(const CongestionPolicy& policy, u64 entropy = 9U)
    {
        const CongestionState held = ctl->state();
        ctl->~CongestionController();
        ctl = make_congestion(policy, kBottleneckMss, &held, m_slot, delivery, entropy, m_coupling);
        REQUIRE(ctl != nullptr);
    }

    void set_rate(u64 rate) { m_link->rate = rate; }
    void set_loss(u32 permille) { m_loss = permille; }
    // Starts the generator that draws the random loss (and a CE ramp's marks) at `seed`: one loss pattern each.
    void set_seed(u64 seed) { m_seed = seed; }
    // Whether each acknowledged packet carries the time it left the bottleneck's far end (CongestionPacket's
    // received_ns), on a receiver clock `offset_ns` ahead of the sender's.
    void set_timestamps(bool on, u64 offset_ns = 0U)
    {
        m_timestamps = on;
        m_clock_offset_ns = offset_ns;
    }
    // A loaded return path: from `first_ns`, every `period_ns` (0: once), the far end's upload builds a FIFO queue
    // ahead of its ACKs that grows to `peak_ns` of delay over `rise_ns` and then drains, so every ACK that leaves the
    // far end while it drains arrives at once: the round trip rises by `peak_ns` and falls back within one drain
    // (compressed ACKs). A queue drains before the next builds, so ACKs keep their order. Set before the packets it
    // delays leave; `peak_ns` 0 for none.
    void set_return_queue(u64 first_ns, u64 period_ns, u64 rise_ns, u64 peak_ns)
    {
        REQUIRE((period_ns == 0U || rise_ns + peak_ns <= period_ns));
        REQUIRE(m_return == nullptr);
        m_return_first_ns = first_ns;
        m_return_period_ns = period_ns;
        m_return_rise_ns = rise_ns;
        m_return_peak_ns = peak_ns;
    }
    // Two-way traffic: the far end acknowledges every `ack_every`th packet that reaches it, or the first one waiting
    // once `ack_delay_ns` has passed (RFC 9000 section 13.2.1; 25 ms, max_ack_delay's default), with one `ack_bytes`
    // datagram through `link`, the reverse flow's bottleneck (which outlives this flow), queued behind that flow's data
    // and dropped by its full buffer. An ACK acknowledges in one frame every packet that reached the far end and that
    // no ACK delivered has covered (QUIC's ACK ranges), so a dropped ACK's packets wait for the next, or for the ACK a
    // probe timeout elicits when none comes. With `echo` set, each packet also writes its bytes to that flow, an echo
    // server whose data starts at none. Run both flows with run_flows, where the far end's events take their places
    // among the reverse flow's sends.
    void set_return_link(Link& link, u64 ack_bytes, Flow* echo = nullptr, u64 ack_every = 1U,
                         u64 ack_delay_ns = kNanosPerSecond / 40U)
    {
        REQUIRE(m_return_peak_ns == 0U);
        REQUIRE(ack_bytes != 0U);
        REQUIRE(ack_every != 0U);
        REQUIRE((echo == nullptr || echo->m_data == 0U));
        m_return = &link;
        m_ack_bytes = ack_bytes;
        m_echo = echo;
        m_ack_every = ack_every;
        m_ack_delay_ns = ack_delay_ns;
    }
    // The link's step-marking threshold (Link::ce_queue); 0 marks nothing and turns ECN off.
    void set_ce_queue(u64 bytes) { m_link->ce_queue = bytes; }
    // The host's turn: from now each ACK and each send waits for the next multiple of `period_ns` (an event loop
    // that a timer of that resolution wakes), and a turn settles every ACK due before it sends; 0 for exact times.
    // The turns come at `phase_ns` past each multiple of the period (another host's timer), less than the period.
    void set_turn(u64 period_ns, u64 phase_ns = 0U)
    {
        REQUIRE((phase_ns == 0U || phase_ns < period_ns));
        m_turn_ns = period_ns;
        m_turn_phase_ns = phase_ns;
    }
    // An open-loop source: from now, each of `sends` enters the link at its recorded time, whatever the controller
    // holds, and the flow's data ends with the last; its far end still acknowledges and echoes what arrives. `sends`
    // outlives the flow.
    template <usize N> void set_recorded(const RecordedSend (&sends)[N])
    {
        m_recorded = sends;
        m_recorded_count = N;
        m_recorded_next = 0U;
        m_recorded_start_ns = now;
        m_data = kInfiniteData;
    }
    // Bytes the application has written so far; kInfiniteData for a bulk transfer.
    void set_data(u64 bytes) { m_data = bytes; }
    void add_data(u64 bytes) { m_data += bytes; }
    // A media source: from now, a frame every `frame_ns` of the controller's target rate (CongestionState's), which
    // waits in the sender's queue until sent.
    void set_media(u64 frame_ns)
    {
        m_frame_period_ns = frame_ns;
        m_frame_ns = now;
        m_data = sent_bytes;
    }
    // Bytes the source wrote that have not left (the media queue).
    [[nodiscard]] u64 backlog() const { return m_data - sent_bytes; }

    // Runs until `until_ns`, calling `watch` after each ACK frame.
    template <typename Watch> void run(u64 until_ns, Watch watch)
    {
        while (now < until_ns)
        {
            const u64 next = next_event_ns();
            if (next >= until_ns)
            {
                now = until_ns;
                return;
            }
            if (step(next))
            {
                watch();
            }
        }
    }

    void run(u64 until_ns)
    {
        run(until_ns, [] {});
    }

    CongestionController* ctl = nullptr;
    DeliveryRateSampler delivery;
    QuicRtt rtt;
    u64 now = 0U;
    u64 in_flight = 0U;
    u64 sent_bytes = 0U;    // the source's bytes sent
    u64 padding_bytes = 0U; // padding sent for bandwidth probes
    u64 acked_bytes = 0U;
    u64 lost_bytes = 0U;
    u64 dropped = 0U;
    // Losses of packets sent after the last reduction began: each starts a recovery period (RFC 9002 section 7.3.2).
    u64 fresh_losses = 0U;
    u64 acks_dropped = 0U; // ACK datagrams the return link's buffer dropped (set_return_link)
    u64 marked = 0U;
    u64 max_queue = 0U;
    u64 max_backlog = 0U; // the media queue's largest, as each frame is written
    u64 frames = 0U;

    // The bottleneck's queue in bytes now.
    [[nodiscard]] u64 queue_bytes() const { return m_link->queue_bytes(now); }

    // When this flow's next event comes, an ACK frame, a send, a media frame or a packet reaching the far end;
    // kNeverNs for none. It reads the controller now.
    [[nodiscard]] u64 next_event_ns()
    {
        const u64 ack = turn((m_head != m_tail) ? event_ns(m_head) : kNeverNs);
        const u64 send = turn(next_send_ns());
        const u64 frame = (m_frame_period_ns != 0U) ? m_frame_ns : kNeverNs;
        const u64 arrival = next_arrival_ns();
        u64 first = (ack <= send) ? ack : send;
        m_event = (ack <= send) ? Event::Ack : Event::Send;
        if (frame < first)
        {
            first = frame;
            m_event = Event::Frame;
        }
        if (arrival < first)
        {
            first = arrival;
            m_event = Event::Arrival;
        }
        return first;
    }

    // Moves to `at_ns`, the time the last next_event_ns() returned, and handles that event: true for an ACK frame.
    bool step(u64 at_ns)
    {
        now = (at_ns > now) ? at_ns : now;
        switch (m_event)
        {
            case Event::Frame:
                write_frame();
                return false;
            case Event::Arrival:
                arrive();
                return false;
            case Event::Ack:
                settle();
                return true;
            case Event::Send:
                transmit();
                return false;
        }
        return false;
    }

private:
    static constexpr usize kFlight = 8192U;

    enum class Event : u8
    {
        Ack,
        Send,
        Frame,
        Arrival,
    };

    struct Flight
    {
        CongestionPacket packet;
        u64 far_ns = 0U; // when it reaches the far end
        u64 ack_ns = 0U; // when its ACK arrives; kNeverNs while a return link has not taken one (set_return_link)
        u64 frame = 0U;  // the return-link ACK that covers it, which acknowledges its packets in one frame; 0: its own
        bool dropped = false;
        bool ce = false;
        bool ack_dropped = false; // the return link dropped an ACK that covered it
    };

    // When the ACK of the delivered packet `index` arrives: its own or a later one's that covers it, or, when the
    // return link dropped its ACK and no later one has come, the ACK a probe timeout elicits.
    [[nodiscard]] u64 acked_ns(u64 index) const
    {
        const Flight& f = m_flight[index % kFlight];
        if (f.ack_ns != kNeverNs || !f.ack_dropped)
        {
            return f.ack_ns;
        }
        return f.far_ns + m_one_way_ns + 3U * rtt.smoothed_ns / 2U;
    }

    // A delivered packet's ACK arrives at acked_ns; a dropped one is found lost at the next ACK, or after a probe
    // timeout when it is the last.
    [[nodiscard]] u64 event_ns(u64 index) const
    {
        const Flight& f = m_flight[index % kFlight];
        if (!f.dropped)
        {
            return acked_ns(index);
        }
        for (u64 i = index + 1U; i != m_tail; ++i)
        {
            if (!m_flight[i % kFlight].dropped)
            {
                const u64 later = acked_ns(i);
                return (later > f.ack_ns) ? later : f.ack_ns;
            }
        }
        return f.ack_ns + 3U * rtt.smoothed_ns / 2U;
    }

    // When the next delivered packet reaches the far end; kNeverNs for none.
    [[nodiscard]] u64 next_far_ns()
    {
        m_far = (m_far > m_head) ? m_far : m_head;
        while (m_far != m_tail && m_flight[m_far % kFlight].dropped)
        {
            ++m_far;
        }
        return (m_far != m_tail) ? m_flight[m_far % kFlight].far_ns : kNeverNs;
    }

    // The far end's next event while a return link takes its ACKs: a packet's arrival or the ACK delay's end.
    [[nodiscard]] u64 next_arrival_ns()
    {
        if (m_return == nullptr)
        {
            return kNeverNs;
        }
        const u64 packet = next_far_ns();
        return (m_ack_due_ns < packet) ? m_ack_due_ns : packet;
    }

    // The far end's event: the ACK delay ends, or a packet arrives, its bytes going to the echo and its arrival
    // counting toward the next ACK.
    void arrive()
    {
        if (m_ack_due_ns < next_far_ns())
        {
            send_ack();
            return;
        }
        const u64 index = m_far++;
        if (m_echo != nullptr)
        {
            m_echo->add_data(m_flight[index % kFlight].packet.bytes);
        }
        if (++m_unacked >= m_ack_every)
        {
            send_ack();
        }
        else if (m_unacked == 1U)
        {
            m_ack_due_ns = now + m_ack_delay_ns;
        }
    }

    // An ACK datagram leaves the far end into the return link, covering every packet that has reached it and that no
    // delivered ACK has covered; a full buffer drops it.
    void send_ack()
    {
        m_unacked = 0U;
        m_ack_due_ns = kNeverNs;
        const bool full = m_return->queue_bytes(now) + m_ack_bytes > m_return->buffer;
        if (!full)
        {
            const u64 start = (m_return->free_ns > now) ? m_return->free_ns : now;
            m_return->free_ns = start + m_ack_bytes * kBottleneckSecond / m_return->rate;
        }
        acks_dropped += full ? 1U : 0U;
        for (u64 i = (m_covered > m_head) ? m_covered : m_head; i != m_far; ++i)
        {
            Flight& f = m_flight[i % kFlight];
            if (!f.dropped && f.ack_ns == kNeverNs)
            {
                f.ack_dropped = full;
                f.ack_ns = full ? kNeverNs : m_return->free_ns + m_one_way_ns;
                f.frame = m_far; // the largest packet it acknowledges, plus one: never 0
            }
        }
        m_covered = full ? m_covered : m_far;
    }

    // When an ACK that leaves the far end at `far_ns` arrives (set_return_queue).
    [[nodiscard]] u64 returned_ns(u64 far_ns) const
    {
        if (m_return_peak_ns == 0U || far_ns < m_return_first_ns)
        {
            return far_ns + m_one_way_ns;
        }
        const u64 since = far_ns - m_return_first_ns;
        const u64 into = (m_return_period_ns != 0U) ? since % m_return_period_ns : since;
        u64 queue = 0U;
        if (into < m_return_rise_ns)
        {
            queue = m_return_peak_ns * into / m_return_rise_ns;
        }
        else if (into < m_return_rise_ns + m_return_peak_ns)
        {
            queue = m_return_rise_ns + m_return_peak_ns - into; // drains as fast as time passes
        }
        return far_ns + queue + m_one_way_ns;
    }

    // The host turn `at_ns` waits for.
    [[nodiscard]] u64 turn(u64 at_ns) const
    {
        if (m_turn_ns == 0U || at_ns >= kNeverNs - m_turn_ns)
        {
            return at_ns;
        }
        if (at_ns <= m_turn_phase_ns)
        {
            return m_turn_phase_ns;
        }
        return (at_ns - m_turn_phase_ns + m_turn_ns - 1U) / m_turn_ns * m_turn_ns + m_turn_phase_ns;
    }

    [[nodiscard]] u64 next_send_ns()
    {
        if (m_recorded != nullptr)
        {
            if (m_recorded_next == m_recorded_count || m_tail - m_head == kFlight)
            {
                return kNeverNs;
            }
            const u64 at = m_recorded_start_ns + m_recorded[m_recorded_next].at_us * 1000U;
            return (at > now) ? at : now;
        }
        const bool data = sent_bytes + kBottleneckMss <= m_data || m_data == kInfiniteData;
        if (!data && ctl->probe_bytes() == 0U)
        {
            delivery.on_app_limited(in_flight);
            ctl->on_app_limited(in_flight);
            return kNeverNs;
        }
        if (in_flight + kBottleneckMss > ctl->window())
        {
            ctl->on_limited(CongestionHold::Window, now);
            return kNeverNs;
        }
        if (m_tail - m_head == kFlight)
        {
            ctl->on_limited(CongestionHold::Storage, now); // the fixture's record of the flight is full
            return kNeverNs;
        }
        const CongestionPace pace = ctl->pace(rtt);
        const u64 release = m_pacer.release_ns(now, pace.rate, pace.burst, pace.quantum);
        if (release > now)
        {
            ctl->on_limited(CongestionHold::Pacer, now);
        }
        return release;
    }

    void write_frame()
    {
        m_data += ctl->state().target_rate * m_frame_period_ns / kBottleneckSecond;
        m_frame_ns += m_frame_period_ns;
        ++frames;
        max_backlog = (backlog() > max_backlog) ? backlog() : max_backlog;
    }

    void transmit()
    {
        const u64 bytes = (m_recorded != nullptr) ? m_recorded[m_recorded_next++].bytes : kBottleneckMss;
        Flight& f = m_flight[m_tail % kFlight];
        f = Flight{};
        f.packet.bytes = bytes;
        f.packet.number = m_number++;
        f.packet.sent_ns = now;
        f.packet.train = m_pacer.train(now);
        f.packet.space = QuicSpace::Application;
        in_flight += bytes;
        const bool data = sent_bytes + bytes <= m_data || m_data == kInfiniteData;
        sent_bytes += data ? bytes : 0U;
        padding_bytes += data ? 0U : bytes;
        f.packet.delivery = delivery.on_sent(bytes, in_flight, now);
        ctl->on_sent(f.packet, in_flight, now);
        const CongestionPace pace = ctl->pace(rtt);
        m_pacer.on_sent(bytes, now, pace.rate, pace.burst);
        const u64 queue = queue_bytes();
        max_queue = (queue > max_queue) ? queue : max_queue;
        m_seed = m_seed * 6364136223846793005U + 1442695040888963407U;
        const bool random_loss = m_loss != 0U && (m_seed >> 33U) % 1000U < m_loss;
        const u64 start = (m_link->free_ns > now) ? m_link->free_ns : now;
        if (queue + bytes > m_link->buffer || random_loss)
        {
            f.dropped = true;
            f.ack_ns = returned_ns(start + m_one_way_ns);
            ++dropped;
        }
        else
        {
            m_link->free_ns = start + bytes * kBottleneckSecond / m_link->rate;
            f.far_ns = m_link->free_ns + m_one_way_ns;
            f.ack_ns = (m_return != nullptr) ? kNeverNs : returned_ns(f.far_ns);
            f.packet.received_ns = m_timestamps ? m_link->free_ns + m_one_way_ns + m_clock_offset_ns : kNeverNs;
            const u64 over = (m_link->ce_queue != 0U && queue > m_link->ce_queue) ? queue - m_link->ce_queue : 0U;
            f.ce = over != 0U && (m_link->ce_ramp == 0U || (m_seed >> 11U) % m_link->ce_ramp < over);
        }
        ++m_tail;
    }

    void settle()
    {
        Flight f = m_flight[m_head % kFlight];
        ++m_head;
        in_flight -= f.packet.bytes;
        if (f.dropped)
        {
            lost_bytes += f.packet.bytes;
            delivery.on_lost(f.packet.bytes);
            const u64 reductions = ctl->state().reductions;
            fresh_losses += (m_reduced_ns == kNeverNs || f.packet.sent_ns > m_reduced_ns) ? 1U : 0U;
            ctl->on_lost(f.packet, now);
            m_reduced_ns = (ctl->state().reductions != reductions) ? now : m_reduced_ns;
            return;
        }
        // One ACK frame: this packet and the delivered ones after it that the same return-link ACK covers.
        delivery.on_ack_begin();
        u64 packets = 0U;
        u64 ce = 0U;
        for (;;)
        {
            acked_bytes += f.packet.bytes;
            delivery.on_acked(f.packet.delivery, f.packet.bytes, f.packet.sent_ns, f.packet.number, now,
                              f.packet.received_ns);
            ctl->on_acked(f.packet, now);
            ++packets;
            ce += f.ce ? 1U : 0U;
            const Flight& next = m_flight[m_head % kFlight];
            if (f.frame == 0U || m_head == m_tail || next.dropped || next.frame != f.frame)
            {
                break;
            }
            f = next;
            ++m_head;
            in_flight -= f.packet.bytes;
        }
        rtt.sample(now - f.packet.sent_ns, 0U, true, 0U, now);
        delivery.on_ack_end(rtt.min_ns);
        if (m_link->ce_queue != 0U)
        {
            marked += ce;
            ctl->on_ecn(packets, ce, f.packet.sent_ns, now);
        }
        ctl->on_ack_end(rtt, true, in_flight, now);
    }

    Link m_own;
    Link* m_link;
    u64 m_one_way_ns;
    CongestionCoupling* m_coupling = nullptr;
    u64 m_data = kInfiniteData;
    u64 m_frame_period_ns = 0U;
    u64 m_frame_ns = kNeverNs;
    const RecordedSend* m_recorded = nullptr; // set_recorded's sends, the next to enter, and when the recording began
    usize m_recorded_count = 0U;
    usize m_recorded_next = 0U;
    u64 m_recorded_start_ns = 0U;
    u32 m_loss = 0U;
    u64 m_reduced_ns = kNeverNs; // when the last reduction began (fresh_losses)
    bool m_timestamps = true;
    u64 m_clock_offset_ns = 0U;
    u64 m_turn_ns = 0U;
    u64 m_turn_phase_ns = 0U;
    u64 m_return_first_ns = 0U;
    u64 m_return_period_ns = 0U;
    u64 m_return_rise_ns = 0U;
    u64 m_return_peak_ns = 0U;
    Link* m_return = nullptr;
    u64 m_ack_bytes = 0U;
    Flow* m_echo = nullptr;
    u64 m_ack_every = 1U;
    u64 m_ack_delay_ns = 0U;
    u64 m_ack_due_ns = kNeverNs; // when the far end acknowledges the packets waiting for an ACK
    u64 m_unacked = 0U;          // packets that reached the far end since its last ACK
    u64 m_far = 0U;     // the first packet that may not have reached the far end
    u64 m_covered = 0U; // the first packet that no ACK on the return link has covered
    Event m_event = Event::Send;
    u64 m_seed = 0x853C49E6748FEA9BU;
    u64 m_number = 0U;
    u64 m_head = 0U;
    u64 m_tail = 0U;
    std::unique_ptr<Flight[]> m_flight = std::make_unique<Flight[]>(kFlight);
    CongestionSlot m_slot;
    Pacer m_pacer;
};

// Runs flows that share a link until `until_ns`, every event in time order (a tie to the earlier flow), calling
// `watch` after each ACK frame. A flow's next event reads only its own state, so it holds until that flow steps.
template <typename Watch> void run_flows(std::initializer_list<Flow*> flows, u64 until_ns, Watch watch)
{
    for (;;)
    {
        Flow* first = nullptr;
        u64 next = kNeverNs;
        for (Flow* flow : flows)
        {
            const u64 at = flow->next_event_ns();
            if (at < next)
            {
                next = at;
                first = flow;
            }
        }
        if (next >= until_ns)
        {
            for (Flow* flow : flows)
            {
                flow->now = until_ns;
            }
            return;
        }
        if (first->step(next))
        {
            watch();
        }
    }
}

} // namespace crd::net::testing
