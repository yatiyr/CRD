#pragma once

// A simulated bottleneck that the congestion controller tests share (NET-PATH; docs/design/network-foundation.md#bbr
// and #prague): flows of one controller each, with its delivery rate sampler and pacer, driven as a connection drives
// them, over a link of a rate, a drop-tail buffer and a step-marking queue that one flow owns or several share, each
// flow with its own propagation delay and random loss, sending bulk data or a media source's frames (#scream), its
// packets' receive times reported as QUIC receive timestamps would report them (#gcc) unless turned off, and padding
// when the controller's bandwidth probe wants bytes the source has not written (CongestionController::probe_bytes),
// its sender woken at exact times or, as an event loop on a coarse timer, once a host turn, and its ACKs queued on a
// loaded return path that then drains (compressed ACKs).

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
        m_return_first_ns = first_ns;
        m_return_period_ns = period_ns;
        m_return_rise_ns = rise_ns;
        m_return_peak_ns = peak_ns;
    }
    // The link's step-marking threshold (Link::ce_queue); 0 marks nothing and turns ECN off.
    void set_ce_queue(u64 bytes) { m_link->ce_queue = bytes; }
    // The host's turn: from now each ACK and each send waits for the next multiple of `period_ns` (an event loop
    // that a timer of that resolution wakes), and a turn settles every ACK due before it sends; 0 for exact times.
    void set_turn(u64 period_ns) { m_turn_ns = period_ns; }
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
    u64 marked = 0U;
    u64 max_queue = 0U;
    u64 max_backlog = 0U; // the media queue's largest, as each frame is written
    u64 frames = 0U;

    // The bottleneck's queue in bytes now.
    [[nodiscard]] u64 queue_bytes() const { return m_link->queue_bytes(now); }

    // When this flow's next event comes, an ACK frame or a send; kNeverNs for none. It reads the controller now.
    [[nodiscard]] u64 next_event_ns()
    {
        m_ack_ns = turn((m_head != m_tail) ? event_ns(m_flight[m_head % kFlight]) : kNeverNs);
        m_send_ns = turn(next_send_ns());
        const u64 first = (m_ack_ns < m_send_ns) ? m_ack_ns : m_send_ns;
        return (m_frame_period_ns != 0U && m_frame_ns < first) ? m_frame_ns : first;
    }

    // Moves to `at_ns`, the time the last next_event_ns() returned, and handles that event: true for an ACK frame.
    bool step(u64 at_ns)
    {
        now = (at_ns > now) ? at_ns : now;
        if (m_frame_period_ns != 0U && m_frame_ns < m_ack_ns && m_frame_ns < m_send_ns)
        {
            write_frame();
            return false;
        }
        if (m_ack_ns <= m_send_ns)
        {
            settle();
            return true;
        }
        transmit();
        return false;
    }

private:
    static constexpr usize kFlight = 8192U;

    struct Flight
    {
        CongestionPacket packet;
        u64 ack_ns = 0U;
        bool dropped = false;
        bool ce = false;
    };

    // A delivered packet's ACK arrives at ack_ns; a dropped one is found lost at the next ACK, or after a probe
    // timeout when it is the last.
    [[nodiscard]] u64 event_ns(const Flight& f) const
    {
        if (!f.dropped)
        {
            return f.ack_ns;
        }
        for (u64 i = m_head + 1U; i != m_tail; ++i)
        {
            const Flight& later = m_flight[i % kFlight];
            if (!later.dropped)
            {
                return (later.ack_ns > f.ack_ns) ? later.ack_ns : f.ack_ns;
            }
        }
        return f.ack_ns + 3U * rtt.smoothed_ns / 2U;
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
        return (at_ns + m_turn_ns - 1U) / m_turn_ns * m_turn_ns;
    }

    [[nodiscard]] u64 next_send_ns()
    {
        const bool data = sent_bytes + kBottleneckMss <= m_data || m_data == kInfiniteData;
        if (!data && ctl->probe_bytes() == 0U)
        {
            delivery.on_app_limited(in_flight);
            return kNeverNs;
        }
        if (in_flight + kBottleneckMss > ctl->window())
        {
            ctl->on_limited(true, now);
            return kNeverNs;
        }
        if (m_tail - m_head == kFlight)
        {
            return kNeverNs;
        }
        const u64 release =
            m_pacer.release_ns(now, ctl->pacing_rate(rtt), ctl->burst(rtt), ctl->release_quantum(rtt));
        if (release > now)
        {
            ctl->on_limited(false, now);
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
        Flight& f = m_flight[m_tail % kFlight];
        f = Flight{};
        f.packet.bytes = kBottleneckMss;
        f.packet.number = m_number++;
        f.packet.sent_ns = now;
        f.packet.train = m_pacer.train(now);
        f.packet.space = QuicSpace::Application;
        in_flight += kBottleneckMss;
        const bool data = sent_bytes + kBottleneckMss <= m_data || m_data == kInfiniteData;
        sent_bytes += data ? kBottleneckMss : 0U;
        padding_bytes += data ? 0U : kBottleneckMss;
        f.packet.delivery = delivery.on_sent(kBottleneckMss, in_flight, now);
        ctl->on_sent(f.packet, in_flight, now);
        m_pacer.on_sent(kBottleneckMss, now, ctl->pacing_rate(rtt), ctl->burst(rtt));
        const u64 queue = queue_bytes();
        max_queue = (queue > max_queue) ? queue : max_queue;
        m_seed = m_seed * 6364136223846793005U + 1442695040888963407U;
        const bool random_loss = m_loss != 0U && (m_seed >> 33U) % 1000U < m_loss;
        const u64 start = (m_link->free_ns > now) ? m_link->free_ns : now;
        if (queue + kBottleneckMss > m_link->buffer || random_loss)
        {
            f.dropped = true;
            f.ack_ns = returned_ns(start + m_one_way_ns);
            ++dropped;
        }
        else
        {
            m_link->free_ns = start + kBottleneckMss * kBottleneckSecond / m_link->rate;
            f.ack_ns = returned_ns(m_link->free_ns + m_one_way_ns);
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
            ctl->on_lost(f.packet, now);
            return;
        }
        acked_bytes += f.packet.bytes;
        delivery.on_ack_begin();
        delivery.on_acked(f.packet.delivery, f.packet.bytes, f.packet.sent_ns, f.packet.number, now,
                          f.packet.received_ns);
        ctl->on_acked(f.packet, now);
        rtt.sample(now - f.packet.sent_ns, 0U, true, 0U, now);
        delivery.on_ack_end(rtt.min_ns);
        if (m_link->ce_queue != 0U)
        {
            marked += f.ce ? 1U : 0U;
            ctl->on_ecn(1U, f.ce ? 1U : 0U, f.packet.sent_ns, now);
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
    u32 m_loss = 0U;
    bool m_timestamps = true;
    u64 m_clock_offset_ns = 0U;
    u64 m_turn_ns = 0U;
    u64 m_return_first_ns = 0U;
    u64 m_return_period_ns = 0U;
    u64 m_return_rise_ns = 0U;
    u64 m_return_peak_ns = 0U;
    u64 m_seed = 0x853C49E6748FEA9BU;
    u64 m_ack_ns = kNeverNs;
    u64 m_send_ns = kNeverNs;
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
