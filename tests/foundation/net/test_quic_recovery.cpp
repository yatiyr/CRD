// crd-net -- QUIC acknowledgements and loss recovery (4.2a; docs/design/network-foundation.md#quic-recovery): the
// receive ranges and when an ACK is owed (RFC 9000 section 13.2), the ACK frames written and read back, RFC 9002's
// RTT estimator worked by hand, loss by both thresholds, the probe timeout and its backoff, the Application space held
// until confirmation, the client's anti-deadlock probe, the amplification-blocked server, key discards, persistent
// congestion, acknowledgements of numbers never sent (RFC 9000 sections 13.1 and 21.4) and spurious losses raising the
// thresholds (RFC 9002 section 6.1 by RFC 8985's mechanism) within their caps, and a Retry starting recovery over
// (section 6.3) with the first flight's time as the initial estimate (section 6.2.2). And receive timestamps
// (draft-ietf-quic-receive-ts-04, #receive-timestamps): the log's latest times of acknowledged packets in a frame the
// room allows, read back for the sender's packets on the peer's clock, and implausible reports giving none. And packets
// a scheduled handover may take (#handover): kept out of persistent congestion, their RTT samples named. And
// multipath's paths (RFC 10069 section 5, S78): slots opened and closed, each path's numbers, estimate, loss
// detection, thresholds and probe backoff its own under one timer, the minimum RTT restarted when acknowledgements
// change path (section 5.4), a closed path's packets lost outside every estimate, and every path's owed ACK.

#include <crd/containers/array.hpp>
#include <crd/net/quic_recovery.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::containers::WireReader;
using crd::crypto::QuicSide;
using namespace crd::net;

constexpr u64 kMs = 1000000U;
constexpr u64 kMaxAckDelay = 25U * kMs;
constexpr QuicAckRule kRfcRule{.max_ack_delay_ns = kMaxAckDelay}; // RFC 9000 section 13.2's

// An ACK frame as read_quic_frame hands it over: written from ranges (largest first), then read.
struct AckFrame
{
    u8        bytes[512] = {};
    QuicFrame frame;

    AckFrame(ConstSpan<QuicAckRange> ranges, u64 delay = 0U)
    {
        const usize written = write_quic_ack(ranges, delay, nullptr, Span<u8>(bytes, sizeof(bytes)));
        REQUIRE(written != 0U);
        WireReader in(ConstSpan<u8>(bytes, written));
        REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
        REQUIRE(frame.kind == QuicFrameKind::Ack);
    }
    [[nodiscard]] const QuicAck& ack() const { return frame.ack; }
};

AckFrame ack_of(u64 smallest, u64 largest, u64 delay = 0U)
{
    const QuicAckRange range{smallest, largest};
    return AckFrame(ConstSpan<QuicAckRange>(&range, 1U), delay);
}

// The events in order: 'a' acknowledged, 'l' lost, 'd' discarded, with the packet numbers and path slots. With
// `watch` set, `on_path` counts the events whose packet was on its path's estimate when the event came.
struct Events final : QuicRecoveryEvents
{
    char  kinds[64]   = {};
    u64   numbers[64] = {};
    u8    paths[64]   = {};
    usize count       = 0U;
    const QuicRecovery* watch = nullptr;
    usize on_path = 0U;

    void on_acked(QuicSpace space, const QuicSentPacket& packet) noexcept override { add('a', space, packet); }
    void on_lost(QuicSpace space, const QuicSentPacket& packet) noexcept override { add('l', space, packet); }
    void on_discarded(QuicSpace space, const QuicSentPacket& packet) noexcept override
    {
        add('d', space, packet);
    }
    // Spurious losses, apart: their loss was the event.
    void on_spurious(QuicSpace /*space*/, const QuicSentPacket& packet, u64 lost_ns) noexcept override
    {
        spurious_bytes += packet.in_flight ? packet.bytes : 0U;
        spurious_lost_ns = lost_ns;
        ++spurious;
    }
    usize spurious = 0U;
    u64   spurious_bytes = 0U;
    u64   spurious_lost_ns = 0U;

    void add(char kind, QuicSpace space, const QuicSentPacket& packet) noexcept
    {
        if (count < 64U)
        {
            kinds[count]   = kind;
            numbers[count] = packet.number;
            paths[count]   = packet.path;
            ++count;
        }
        on_path += (watch != nullptr && watch->on_path(space, packet)) ? 1U : 0U;
    }
    [[nodiscard]] usize of(char kind) const
    {
        usize n = 0U;
        for (usize i = 0U; i < count; ++i)
        {
            n += (kinds[i] == kind) ? 1U : 0U;
        }
        return n;
    }
};

QuicSentPacket packet(u64 number, u64 sent_ns, bool ack_eliciting = true, u32 bytes = 1200U)
{
    QuicSentPacket out;
    out.number        = number;
    out.sent_ns       = sent_ns;
    out.ack_eliciting = ack_eliciting;
    out.in_flight     = ack_eliciting;
    out.bytes         = bytes;
    out.token         = static_cast<u32>(number);
    return out;
}

struct Fixture
{
    QuicSentEntry initial[16];
    QuicSentEntry handshake[16];
    QuicSentEntry application[64];
    QuicRecovery  recovery;
    Events        events;

    explicit Fixture(QuicSide side = QuicSide::Client)
        : recovery(QuicRecoveryConfig{side}, Span<QuicSentEntry>(initial, 16U), Span<QuicSentEntry>(handshake, 16U),
                   Span<QuicSentEntry>(application, 64U))
    {
    }
    void send(QuicSpace space, u64 number, u64 sent_ns, bool ack_eliciting = true)
    {
        REQUIRE(recovery.on_sent(space, packet(number, sent_ns, ack_eliciting), events) == QuicRecoveryError::None);
    }
    QuicAckOutcome ack(QuicSpace space, u64 smallest, u64 largest, u64 now_ns, u64 delay = 0U)
    {
        const AckFrame frame = ack_of(smallest, largest, delay);
        return recovery.on_ack(space, frame.ack(), now_ns, events);
    }
    // A confirmed client whose first RTT sample is `rtt` (taken at `rtt`, from packet 0 of the Application space).
    void confirmed_with_rtt(u64 rtt)
    {
        recovery.confirm_handshake(0U);
        send(QuicSpace::Application, 0U, 0U);
        REQUIRE(ack(QuicSpace::Application, 0U, 0U, rtt).rtt_sampled);
    }
};

u64 max_of(u64 a, u64 b)
{
    return (a > b) ? a : b;
}

bool same_ranges(ConstSpan<QuicAckRange> got, std::initializer_list<QuicAckRange> want)
{
    if (got.size() != want.size())
    {
        return false;
    }
    usize i = 0U;
    for (const QuicAckRange& range : want)
    {
        if (got[i].smallest != range.smallest || got[i].largest != range.largest)
        {
            return false;
        }
        ++i;
    }
    return true;
}
} // namespace

TEST_CASE("quic recovery: received numbers merge into ranges, largest first", "[net][quic][recovery]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (const u64 number : {0U, 1U, 2U, 5U, 4U, 9U, 7U})
    {
        CHECK(tracker.on_received(number, false, Ecn::NotEct, 0U, kRfcRule));
    }
    CHECK(same_ranges(tracker.ranges(), {{9U, 9U}, {7U, 7U}, {4U, 5U}, {0U, 2U}}));
    CHECK(tracker.on_received(3U, false, Ecn::NotEct, 0U, kRfcRule)); // joins two ranges
    CHECK(tracker.on_received(8U, false, Ecn::NotEct, 0U, kRfcRule));
    CHECK(same_ranges(tracker.ranges(), {{7U, 9U}, {0U, 5U}}));
    CHECK_FALSE(tracker.on_received(4U, true, Ecn::Ce, 0U, kRfcRule)); // a duplicate changes nothing
    CHECK(tracker.ack_deadline_ns() == kNeverNs);
    CHECK(tracker.ecn().ce == 0U);
    CHECK(same_ranges(tracker.ranges(), {{7U, 9U}, {0U, 5U}}));
}

TEST_CASE("quic recovery: full ranges drop the smallest and leave out anything older", "[net][quic][recovery]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (u64 i = 0U; i < kQuicAckRanges; ++i)
    {
        CHECK(tracker.on_received(10U + 2U * i, false, Ecn::NotEct, 0U, kRfcRule));
    }
    REQUIRE(tracker.ranges().size() == kQuicAckRanges);
    CHECK(tracker.on_received(1U, false, Ecn::NotEct, 0U, kRfcRule)); // older than all: left out
    CHECK(tracker.ranges()[kQuicAckRanges - 1U].smallest == 10U);
    CHECK(tracker.on_received(500U, false, Ecn::NotEct, 0U, kRfcRule)); // the smallest range makes room
    CHECK(tracker.ranges().size() == kQuicAckRanges);
    CHECK(tracker.ranges()[0].largest == 500U);
    CHECK(tracker.ranges()[kQuicAckRanges - 1U].smallest == 12U);
}

TEST_CASE("quic recovery: when an ACK is owed (RFC 9000 13.2.1 and 13.2.2)", "[net][quic][recovery]")
{
    QuicAckTracker app;
    app.reset(QuicSpace::Application);
    CHECK(app.on_received(0U, false, Ecn::NotEct, 100U, kRfcRule));
    CHECK(app.ack_deadline_ns() == kNeverNs); // non-ack-eliciting packets owe nothing
    CHECK(app.on_received(1U, true, Ecn::NotEct, 200U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 200U + kMaxAckDelay);
    CHECK(app.on_received(2U, true, Ecn::NotEct, 300U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 300U); // the second ack-eliciting packet

    u8 room[64];
    REQUIRE(app.write(Span<u8>(room, sizeof(room)), 400U, 3U).bytes != 0U);
    CHECK(app.ack_deadline_ns() == kNeverNs);
    CHECK(app.on_received(4U, true, Ecn::NotEct, 500U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 500U); // a gap before it
    REQUIRE(app.write(Span<u8>(room, sizeof(room)), 500U, 3U).bytes != 0U);
    CHECK(app.on_received(3U, true, Ecn::NotEct, 600U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 600U); // out of order
    REQUIRE(app.write(Span<u8>(room, sizeof(room)), 600U, 3U).bytes != 0U);
    CHECK(app.on_received(5U, true, Ecn::Ce, 700U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 700U); // congestion experienced
    REQUIRE(app.write(Span<u8>(room, sizeof(room)), 700U, 3U).bytes != 0U);
    CHECK(app.on_received(6U, true, Ecn::Ect0, 800U, kRfcRule));
    CHECK(app.ack_deadline_ns() == 800U + kMaxAckDelay); // in order, the first since the last ACK

    for (const QuicSpace space : {QuicSpace::Initial, QuicSpace::Handshake})
    {
        QuicAckTracker tracker;
        tracker.reset(space);
        CHECK(tracker.on_received(0U, true, Ecn::NotEct, 50U, kRfcRule));
        CHECK(tracker.ack_deadline_ns() == 50U); // Initial and Handshake: at once
    }
}

TEST_CASE("quic recovery: a peer's ACK_FREQUENCY threshold and delay (draft-ietf-quic-ack-frequency-14 section 6)",
          "[net][quic][recovery][ack-frequency]")
{
    u8 room[64];
    QuicAckTracker app;
    app.reset(QuicSpace::Application);
    const QuicAckRule three{.max_ack_delay_ns = 5U * kMs, .threshold = 3U, .reordering = 0U};
    // Three ack-eliciting packets wait the requested delay from the first; the fourth is more than the threshold.
    for (u64 number = 0U; number < 3U; ++number)
    {
        CHECK(app.on_received(number, true, Ecn::NotEct, (number + 1U) * kMs, three));
        CHECK(app.ack_deadline_ns() == 6U * kMs);
    }
    CHECK(app.on_received(3U, false, Ecn::NotEct, 4U * kMs, three)); // not ack-eliciting: not counted
    CHECK(app.ack_deadline_ns() == 6U * kMs);
    CHECK(app.on_received(4U, true, Ecn::NotEct, 5U * kMs, three));
    CHECK(app.ack_deadline_ns() == 5U * kMs);
    REQUIRE(app.write(Span<u8>(room, sizeof(room)), 5U * kMs, 3U).bytes != 0U);
    // The count starts again at the frame written.
    CHECK(app.on_received(5U, true, Ecn::NotEct, 7U * kMs, three));
    CHECK(app.ack_deadline_ns() == 12U * kMs);

    // A threshold of 0 acknowledges every ack-eliciting packet at once (the RFC's 1 every second one).
    QuicAckTracker zero;
    zero.reset(QuicSpace::Application);
    const QuicAckRule each{.max_ack_delay_ns = 5U * kMs, .threshold = 0U, .reordering = 1U};
    CHECK(zero.on_received(0U, true, Ecn::NotEct, kMs, each));
    CHECK(zero.ack_deadline_ns() == kMs);
    // A delay of 0 owes the ACK as the packet arrives (a peer may ask it of a side whose min_ack_delay is 0).
    QuicAckTracker prompt;
    prompt.reset(QuicSpace::Application);
    const QuicAckRule no_delay{.max_ack_delay_ns = 0U, .threshold = 9U, .reordering = 1U};
    CHECK(prompt.on_received(0U, true, Ecn::NotEct, 2U * kMs, no_delay));
    CHECK(prompt.ack_deadline_ns() == 2U * kMs);

    // Initial and Handshake packets owe theirs at once whatever the rule.
    QuicAckTracker initial;
    initial.reset(QuicSpace::Initial);
    CHECK(initial.on_received(0U, true, Ecn::NotEct, 3U * kMs, three));
    CHECK(initial.ack_deadline_ns() == 3U * kMs);
}

TEST_CASE("quic recovery: what a data sender asks for, and when it asks again (draft-ietf-quic-ack-frequency-14 "
          "sections 8.1 and 9)",
          "[net][quic][recovery][ack-frequency]")
{
    // A quarter of the window in packets, as a power of two from 2 to kQuicAckRequestPackets, less one.
    struct Window
    {
        u64 packets;
        u64 threshold;
    };
    for (const Window& window :
         {Window{0U, 1U}, Window{7U, 1U}, Window{15U, 1U}, Window{16U, 3U}, Window{31U, 3U}, Window{32U, 7U},
          Window{64U, 15U}, Window{127U, 15U}, Window{128U, 31U}, Window{100000U, 31U}, Window{~u64{0}, 31U}})
    {
        INFO("window " << window.packets);
        CHECK(quic_ack_request(window.packets, ~u64{0}, 40U * kMs, 3U, 1000U).threshold == window.threshold);
    }
    // No more than the window queues past the path: a window the path drains at once asks for RFC 9000's ACK every
    // second packet, whatever its size.
    struct Queued
    {
        u64 window;
        u64 queued;
        u64 threshold;
    };
    for (const Queued& queued :
         {Queued{128U, 0U, 1U}, Queued{128U, 1U, 1U}, Queued{128U, 3U, 1U}, Queued{128U, 4U, 3U}, Queued{128U, 7U, 3U},
          Queued{128U, 8U, 7U}, Queued{128U, 16U, 15U}, Queued{128U, 31U, 15U}, Queued{128U, 32U, 31U},
          Queued{128U, 128U, 31U}, Queued{32U, 32U, 7U}, Queued{~u64{0}, 0U, 1U}, Queued{~u64{0}, 9U, 7U}})
    {
        INFO("window " << queued.window << " queued " << queued.queued);
        CHECK(quic_ack_request(queued.window, queued.queued, 40U * kMs, 3U, 1000U).threshold == queued.threshold);
    }
    // The queued packets: the window's share of the smoothed RTT above the minimum, rounded down, exact at any size.
    struct Share
    {
        u64 window;
        u64 smoothed_ns;
        u64 min_ns;
        u64 packets;
    };
    for (const Share& share :
         {Share{100U, 50U * kMs, 50U * kMs, 0U}, Share{100U, 50U * kMs, 60U * kMs, 0U}, Share{100U, 0U, 0U, 0U},
          Share{100U, 100U * kMs, 50U * kMs, 50U}, Share{100U, 100U * kMs, 75U * kMs, 25U},
          Share{128U, 100U * kMs, 25U * kMs, 96U}, Share{100U, 100U * kMs, 0U, 100U}, Share{0U, 100U * kMs, 0U, 0U},
          Share{100U, 50U * kMs + 390000U, 50U * kMs, 0U}, Share{999U, 1000U * kMs, 999U * kMs, 0U},
          Share{100U, 3U * kMs, kMs, 66U}, Share{~u64{0}, ~u64{0}, 0U, ~u64{0}},
          Share{~u64{0}, ~u64{0}, 1U, ~u64{0} - 1U}, Share{~u64{0}, 2U * kMs, kMs, ~u64{0} / 2U}})
    {
        INFO("window " << share.window << " smoothed " << share.smoothed_ns << " min " << share.min_ns);
        CHECK(quic_queued_packets(share.window, share.smoothed_ns, share.min_ns) == share.packets);
    }
    // A quarter of the smoothed RTT in microseconds, at least the peer's min_ack_delay (and 1) and at most 25 ms.
    struct Delay
    {
        u64 rtt_ns;
        u64 min_us;
        u64 delay_us;
    };
    for (const Delay& delay :
         {Delay{40U * kMs, 1000U, 10000U}, Delay{40U * kMs + 3999U, 1000U, 10000U}, Delay{100U * kMs, 1000U, 25000U},
          Delay{~u64{0}, 1000U, 25000U}, Delay{200000U, 1000U, 1000U}, Delay{200000U, 0U, 50U}, Delay{0U, 0U, 1U},
          Delay{40U * kMs, 30000U, 30000U}})
    {
        INFO("rtt " << delay.rtt_ns << " min " << delay.min_us);
        CHECK(quic_ack_request(64U, 64U, delay.rtt_ns, 3U, delay.min_us).max_ack_delay_us == delay.delay_us);
    }
    // The loss detection's packet threshold is the reordering threshold (section 9), raised as it adapts.
    CHECK(quic_ack_request(64U, 64U, 40U * kMs, kQuicPacketThreshold, 1000U).reordering == kQuicPacketThreshold);
    CHECK(quic_ack_request(64U, 64U, 40U * kMs, kQuicMaxPacketThreshold, 1000U).reordering == kQuicMaxPacketThreshold);

    // Asked again for another threshold or reordering threshold, or a delay outside half to twice the one sent.
    const QuicAckFrequency sent{.threshold = 15U, .max_ack_delay_us = 10000U, .reordering = 3U};
    CHECK_FALSE(quic_ack_request_changed(sent, sent));
    for (const u64 delay : {5000U, 7000U, 19999U, 20000U})
    {
        INFO("delay " << delay);
        CHECK_FALSE(quic_ack_request_changed(sent, {.threshold = 15U, .max_ack_delay_us = delay, .reordering = 3U}));
    }
    for (const u64 delay : {4999U, 20001U, 1U, 25000U})
    {
        INFO("delay " << delay);
        CHECK(quic_ack_request_changed(sent, {.threshold = 15U, .max_ack_delay_us = delay, .reordering = 3U}));
    }
    CHECK(quic_ack_request_changed(sent, {.threshold = 7U, .max_ack_delay_us = 10000U, .reordering = 3U}));
    CHECK(quic_ack_request_changed(sent, {.threshold = 31U, .max_ack_delay_us = 10000U, .reordering = 3U}));
    CHECK(quic_ack_request_changed(sent, {.threshold = 15U, .max_ack_delay_us = 10000U, .reordering = 4U}));
    // The peer's own defaults (threshold 1, its max_ack_delay, reordering 1) differ from any request on a real path.
    const QuicAckFrequency defaults{.threshold = 1U, .max_ack_delay_us = 25000U, .reordering = 1U};
    CHECK(quic_ack_request_changed(defaults, quic_ack_request(8U, 8U, 100U * kMs, 3U, 1000U)));
}

TEST_CASE("quic recovery: a Reordering Threshold above 1 follows the draft's tables 1 and 2 (section 6.2.1)",
          "[net][quic][recovery][ack-frequency]")
{
    // Acknowledgements sent only for reordering: a threshold and a delay no packet here reaches.
    struct Step
    {
        u64 number;
        bool sends;
    };
    const auto run = [](u64 reordering, std::initializer_list<Step> steps)
    {
        const QuicAckRule rule{.max_ack_delay_ns = 1000U * kMs, .threshold = 1000U, .reordering = reordering};
        QuicAckTracker tracker;
        tracker.reset(QuicSpace::Application);
        for (const Step& step : steps)
        {
            INFO("reordering " << reordering << ", packet " << step.number);
            const u64 at = (step.number + 1U) * kMs;
            REQUIRE(tracker.on_received(step.number, true, Ecn::NotEct, at, rule));
            CHECK((tracker.ack_deadline_ns() == at) == step.sends);
            if (step.sends)
            {
                u8 room[64];
                REQUIRE(tracker.write(Span<u8>(room, sizeof(room)), at, 3U).bytes != 0U);
            }
        }
    };
    run(3U, {{0U, false}, {1U, false}, {3U, false}, {4U, false}, {5U, true}, {8U, false}, {9U, true}, {10U, true}});
    run(5U, {{0U, false}, {1U, false}, {3U, false}, {5U, false}, {6U, false}, {7U, true}, {8U, false}, {9U, true}});
    // The second condition: a packet at or below Largest Acked less the threshold (one the sender may have declared
    // lost) is acknowledged at once; a reordered one inside the window waits.
    run(3U, {{0U, false}, {1U, false}, {3U, false}, {4U, false}, {5U, true}, {2U, true}});
    run(3U, {{0U, false}, {1U, false}, {2U, false}, {4U, false}, {3U, false}});
    // 0: reordering hastens nothing; 1: any out-of-order or gapped packet does, RFC 9000's rule.
    run(0U, {{0U, false}, {5U, false}, {1U, false}, {9U, false}});
    run(1U, {{0U, false}, {2U, true}, {1U, true}, {3U, false}});
}

TEST_CASE("quic recovery: packets the tracker forgot are not missing for the reordering test",
          "[net][quic][recovery][ack-frequency]")
{
    // 0 to 9 but 2, reported; the peer acknowledged that ACK frame (RFC 9000 13.2.4), so 0 to 8 are forgotten. With a
    // Reordering Threshold of 5, Largest Reported Missing is 4: 5 to 8 were received, not missing, and 10 waits.
    const QuicAckRule wide{.max_ack_delay_ns = 1000U * kMs, .threshold = 1000U, .reordering = 1000U};
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (const u64 number : {0U, 1U, 3U, 4U, 5U, 6U, 7U, 8U, 9U})
    {
        REQUIRE(tracker.on_received(number, true, Ecn::NotEct, kMs, wide));
    }
    u8 room[64];
    REQUIRE(tracker.write(Span<u8>(room, sizeof(room)), kMs, 3U).largest == 9U);
    tracker.on_ack_acknowledged(9U);
    const QuicAckRule five{.max_ack_delay_ns = 1000U * kMs, .threshold = 1000U, .reordering = 5U};
    REQUIRE(tracker.on_received(10U, true, Ecn::NotEct, 2U * kMs, five));
    CHECK(tracker.ack_deadline_ns() == 1002U * kMs);
    // 11 is missing once 12 arrives; 16 is the threshold past it.
    REQUIRE(tracker.on_received(12U, true, Ecn::NotEct, 3U * kMs, five));
    CHECK(tracker.ack_deadline_ns() == 1002U * kMs);
    REQUIRE(tracker.on_received(16U, true, Ecn::NotEct, 4U * kMs, five));
    CHECK(tracker.ack_deadline_ns() == 4U * kMs);
}

TEST_CASE("quic recovery: a range that fills the storage owes its ACK at once under a peer's rule (section 6)",
          "[net][quic][recovery][ack-frequency]")
{
    // Every packet is acknowledged at least once: with no reordering response and a threshold no gap reaches, the
    // range that fills the storage is acknowledged before the next one could drop the smallest unreported.
    const QuicAckRule rule{.max_ack_delay_ns = 1000U * kMs, .threshold = 1000U, .reordering = 0U};
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (u64 index = 0U; index < kQuicAckRanges; ++index)
    {
        INFO(index);
        REQUIRE(tracker.on_received(2U * index, true, Ecn::NotEct, (index + 1U) * kMs, rule));
        CHECK((tracker.ack_deadline_ns() == (index + 1U) * kMs) == (index + 1U == kQuicAckRanges));
    }
    u8 room[kQuicAckRanges * 4U + 32U];
    const QuicAckWrite written = tracker.write(Span<u8>(room, sizeof(room)), 40U * kMs, 3U);
    REQUIRE(written.bytes != 0U);
    WireReader in(ConstSpan<u8>(room, written.bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(frame.ack.range_count + 1U == kQuicAckRanges); // every range reported
    // A packet joining a range opens none: it waits.
    REQUIRE(tracker.on_received(1U, true, Ecn::NotEct, 41U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 1041U * kMs);
}

TEST_CASE("quic recovery: CE marks, an idle period and IMMEDIATE_ACK under a peer's rule (sections 5, 6.1 and 6.3)",
          "[net][quic][recovery][ack-frequency]")
{
    u8 room[64];
    const QuicAckRule rule{.max_ack_delay_ns = 20U * kMs, .threshold = 10U, .reordering = 0U, .idle_ns = 50U * kMs};
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    // Past a threshold of 1 only the first CE of a run hastens the ACK; a run's later marks wait.
    REQUIRE(tracker.on_received(0U, true, Ecn::Ce, kMs, rule));
    CHECK(tracker.ack_deadline_ns() == kMs);
    REQUIRE(tracker.write(Span<u8>(room, sizeof(room)), kMs, 3U).bytes != 0U);
    REQUIRE(tracker.on_received(1U, true, Ecn::Ce, 2U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 22U * kMs);
    REQUIRE(tracker.on_received(2U, false, Ecn::Ect0, 3U * kMs, rule)); // any packet ends the run
    REQUIRE(tracker.on_received(3U, true, Ecn::Ce, 4U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 4U * kMs);
    REQUIRE(tracker.write(Span<u8>(room, sizeof(room)), 4U * kMs, 3U).bytes != 0U);

    // An ack-eliciting packet more than idle_ns after the last ACK frame written owes its ACK at once.
    REQUIRE(tracker.on_received(4U, true, Ecn::Ect0, 54U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 74U * kMs);
    REQUIRE(tracker.on_received(5U, true, Ecn::Ect0, 55U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 55U * kMs);

    // IMMEDIATE_ACK: an owed ACK is due now; with none owed nothing changes.
    REQUIRE(tracker.write(Span<u8>(room, sizeof(room)), 56U * kMs, 3U).bytes != 0U);
    tracker.expedite(57U * kMs);
    CHECK(tracker.ack_deadline_ns() == kNeverNs);
    REQUIRE(tracker.on_received(6U, true, Ecn::Ect0, 58U * kMs, rule));
    CHECK(tracker.ack_deadline_ns() == 78U * kMs);
    tracker.expedite(59U * kMs);
    CHECK(tracker.ack_deadline_ns() == 59U * kMs);

    // With the RFC's threshold of 1 every CE mark is acknowledged at once, and no idle period counts before an ACK
    // frame was written.
    QuicAckTracker rfc;
    rfc.reset(QuicSpace::Application);
    const QuicAckRule idle_at_once{.max_ack_delay_ns = 20U * kMs, .idle_ns = 0U};
    REQUIRE(rfc.on_received(0U, true, Ecn::Ect0, 100U * kMs, idle_at_once));
    CHECK(rfc.ack_deadline_ns() == 120U * kMs);
    REQUIRE(rfc.write(Span<u8>(room, sizeof(room)), 100U * kMs, 3U).bytes != 0U);
    REQUIRE(rfc.on_received(1U, true, Ecn::Ce, 101U * kMs, kRfcRule));
    CHECK(rfc.ack_deadline_ns() == 101U * kMs);
    REQUIRE(rfc.write(Span<u8>(room, sizeof(room)), 101U * kMs, 3U).bytes != 0U);
    REQUIRE(rfc.on_received(2U, true, Ecn::Ce, 102U * kMs, kRfcRule));
    CHECK(rfc.ack_deadline_ns() == 102U * kMs);
}

TEST_CASE("quic recovery: ACK_FREQUENCY's rule reaches every Application space; IMMEDIATE_ACK its own",
          "[net][quic][recovery][ack-frequency]")
{
    Fixture f;
    const QuicSpace app = QuicSpace::Application;
    CHECK(f.recovery.ack_rule().threshold == 1U);
    CHECK(f.recovery.ack_rule().reordering == 1U);
    CHECK(f.recovery.ack_rule().max_ack_delay_ns == kMaxAckDelay);
    CHECK(f.recovery.on_received(app, 0U, true, Ecn::NotEct, kMs));
    CHECK(f.recovery.ack_deadline_ns(app) == kMs + kMaxAckDelay);
    f.recovery.set_ack_rule(4U, 2U * kMs, 0U);
    CHECK(f.recovery.ack_rule().threshold == 4U);
    CHECK(f.recovery.ack_rule().max_ack_delay_ns == 2U * kMs);
    CHECK(f.recovery.ack_rule().reordering == 0U);
    CHECK(f.recovery.on_received(app, 5U, true, Ecn::NotEct, 2U * kMs)); // after a gap, which no longer hastens it
    CHECK(f.recovery.ack_deadline_ns(app) == 4U * kMs);
    f.recovery.expedite_ack(app, 3U * kMs);
    CHECK(f.recovery.ack_deadline_ns(app) == 3U * kMs);
    f.recovery.expedite_ack(app, 3U * kMs, 2U); // a slot not open: nothing
    CHECK(f.recovery.ack_deadline_ns(app) == 3U * kMs);

    // Once a peer asked, an ack-eliciting packet a smoothed RTT (the initial 333 ms here) after the last ACK frame
    // written is acknowledged at once (section 6.1).
    u8 room[64];
    REQUIRE(f.recovery.write_ack(app, Span<u8>(room, sizeof(room)), 3U * kMs).bytes != 0U);
    CHECK(f.recovery.on_received(app, 6U, true, Ecn::NotEct, 3U * kMs + kQuicInitialRttNs));
    CHECK(f.recovery.ack_deadline_ns(app) == 5U * kMs + kQuicInitialRttNs);
    REQUIRE(f.recovery.write_ack(app, Span<u8>(room, sizeof(room)), 4U * kMs + kQuicInitialRttNs).bytes != 0U);
    CHECK(f.recovery.on_received(app, 7U, true, Ecn::NotEct, 5U * kMs + 2U * kQuicInitialRttNs));
    CHECK(f.recovery.ack_deadline_ns(app) == 5U * kMs + 2U * kQuicInitialRttNs);
}

TEST_CASE("quic recovery: ACK frames carry the ranges, the delay and the ECN counts", "[net][quic][recovery]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (const u64 number : {0U, 1U, 4U, 5U, 9U})
    {
        CHECK(tracker.on_received(number, true, Ecn::NotEct, number * kMs, kRfcRule));
    }
    u8                 room[64];
    const QuicAckWrite written = tracker.write(Span<u8>(room, sizeof(room)), 9U * kMs + 800000U, 3U);
    REQUIRE(written.bytes != 0U);
    CHECK(written.largest == 9U);
    WireReader in(ConstSpan<u8>(room, written.bytes));
    QuicFrame  frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK_FALSE(frame.ack.ecn);
    CHECK(frame.ack.delay == 100U); // 800 us since packet 9 arrived, scaled down by 2^3
    QuicAckRanges walk(frame.ack);
    QuicAckRange  range;
    QuicAckRange  seen[4];
    usize         count = 0U;
    while (walk.next(range) && count < 4U)
    {
        seen[count++] = range;
    }
    CHECK(same_ranges(ConstSpan<QuicAckRange>(seen, count), {{9U, 9U}, {4U, 5U}, {0U, 1U}}));

    // Short room: the largest ranges that fit; no room for even one: nothing, and the ACK stays owed.
    CHECK(tracker.on_received(11U, true, Ecn::Ect1, 11U * kMs, kRfcRule));
    CHECK(tracker.on_received(12U, true, Ecn::Ce, 12U * kMs, kRfcRule));
    CHECK(tracker.write(Span<u8>(room, 3U), 12U * kMs, 3U).bytes == 0U);
    CHECK(tracker.ack_deadline_ns() == 11U * kMs); // owed at once since 11: 10 is missing
    const usize one = quic_ack_bytes(ConstSpan<QuicAckRange>(tracker.ranges().data(), 1U), 0U,
                                     &tracker.ecn());
    REQUIRE(one != 0U);
    const QuicAckWrite trimmed = tracker.write(Span<u8>(room, one), 12U * kMs, 3U);
    REQUIRE(trimmed.bytes == one);
    WireReader again(ConstSpan<u8>(room, trimmed.bytes));
    REQUIRE(read_quic_frame(again, frame) == QuicTransportError::NoError);
    CHECK(frame.ack.ecn);
    CHECK(frame.ack.ect0 == 0U);
    CHECK(frame.ack.ect1 == 1U);
    CHECK(frame.ack.ce == 1U);
    CHECK(frame.ack.largest == 12U);
    CHECK(frame.ack.first_range == 1U);
    CHECK(frame.ack.range_count == 0U);
}

TEST_CASE("quic recovery: PATH_ACK frames carry one path ID's ranges, ECN counts and its slot's receive timestamps",
          "[net][quic][recovery][multipath][receive-timestamps]")
{
    // draft-ietf-quic-receive-ts-04 section 5: PATH_ACK_RECEIVE_TIMESTAMPS reports the packets of its path ID's
    // space, whose records are `own` here; another slot's record (`other`) is never this frame's.
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    QuicReceiveTimestampLog log;
    log.configure(4U, 0U);
    QuicReceiveRecords own;
    QuicReceiveRecords other;
    for (const u64 number : {0U, 1U, 4U})
    {
        CHECK(tracker.on_received(number, true, (number == 4U) ? Ecn::Ce : Ecn::NotEct, number * kMs, kRfcRule));
        log.record(own, number, (number + 1U) * kMs);
    }
    log.record(other, 3U, 6U * kMs);
    u8 room[64];
    // Too small for even one range: nothing, and the ACK stays owed.
    CHECK(tracker.write(Span<u8>(room, 4U), 4U * kMs, 3U, &log, &own, 7U).bytes == 0U);
    CHECK(tracker.ack_deadline_ns() != kNeverNs);
    const QuicAckWrite written = tracker.write(Span<u8>(room, sizeof(room)), 4U * kMs + 800000U, 3U, &log, &own, 7U);
    REQUIRE(written.bytes != 0U);
    CHECK(written.largest == 4U);
    CHECK(tracker.ack_deadline_ns() == kNeverNs);
    WireReader in(ConstSpan<u8>(room, written.bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(in.done());
    CHECK(frame.kind == QuicFrameKind::PathAck);
    CHECK(frame.path_id == 7U);
    CHECK(frame.ack.delay == 100U);
    CHECK(frame.ack.ecn);
    CHECK(frame.ack.ce == 1U);
    CHECK(frame.ack.largest == 4U);
    CHECK(frame.ack.first_range == 0U);
    CHECK(frame.ack.range_count == 1U);
    // The three of `own`, the latest first, from the basis a nanosecond below the first record (1 ms): 4 alone, then
    // 1 and 0 in one Timestamp Range.
    REQUIRE(frame.ack.timestamps);
    CHECK((frame.ack.timestamp_count == 3U && frame.ack.timestamp_range_count == 2U));
    QuicAckTimestamps walk(frame.ack);
    QuicReceiveTimestamp stamp;
    for (const QuicReceiveTimestamp expected :
         {QuicReceiveTimestamp{4U, 4000U}, QuicReceiveTimestamp{1U, 1000U}, QuicReceiveTimestamp{0U, 0U}})
    {
        REQUIRE(walk.next(stamp));
        CHECK((stamp.number == expected.number && stamp.time == expected.time));
    }
    CHECK_FALSE(walk.next(stamp));
    // `own` is taken; `other` stays for its own frame, on the same basis.
    QuicReceiveTimestamp stamps[kQuicMaxReceiveTimestamps];
    const Span<QuicReceiveTimestamp> taken(stamps, kQuicMaxReceiveTimestamps);
    const QuicAckRange all{0U, 9U};
    const ConstSpan<QuicAckRange> every(&all, 1U);
    CHECK(log.take(own, every, taken) == 0U);
    REQUIRE(log.take(other, every, taken) == 1U);
    CHECK((stamps[0].number == 3U && stamps[0].time == 5000U));
    // A path ID above kQuicMaxPathId has no PATH_ACK frame.
    const u64 past = u64{kQuicMaxPathId} + 1U;
    CHECK(tracker.write(Span<u8>(room, sizeof(room)), 5U * kMs, 3U, nullptr, nullptr, past).bytes == 0U);
}

TEST_CASE("quic recovery: an acknowledged ACK frame retires its ranges (RFC 9000 13.2.4)", "[net][quic][recovery]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    for (const u64 number : {0U, 1U, 2U, 5U, 6U, 7U, 9U})
    {
        CHECK(tracker.on_received(number, false, Ecn::NotEct, 0U, kRfcRule));
    }
    tracker.on_ack_acknowledged(5U);
    CHECK(same_ranges(tracker.ranges(), {{9U, 9U}, {6U, 7U}}));
    tracker.on_ack_acknowledged(20U); // the largest received number always stays
    CHECK(same_ranges(tracker.ranges(), {{9U, 9U}}));
}

TEST_CASE("quic recovery: an awaited packet stays unreported until an acknowledged ACK frame reaches the largest "
          "ack-eliciting number",
          "[net][net-path][quic][recovery]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    CHECK_FALSE(tracker.awaited_unreported());
    CHECK(tracker.on_received(0U, false, Ecn::NotEct, 0U, kRfcRule));       // ACK-only: awaits nothing
    CHECK(tracker.on_received(1U, true, Ecn::NotEct, 0U, kRfcRule, false)); // a PING alone: neither
    CHECK_FALSE(tracker.awaited_unreported());
    tracker.on_ack_acknowledged(1U);
    CHECK(tracker.on_received(2U, true, Ecn::NotEct, 0U, kRfcRule)); // data
    CHECK(tracker.awaited_unreported());
    CHECK(tracker.on_received(3U, true, Ecn::NotEct, 0U, kRfcRule, false)); // a PING after it
    CHECK(tracker.on_received(4U, false, Ecn::NotEct, 0U, kRfcRule));
    tracker.on_ack_acknowledged(2U); // short of the PING, the largest ack-eliciting number
    CHECK(tracker.awaited_unreported());
    tracker.on_ack_acknowledged(3U);
    CHECK_FALSE(tracker.awaited_unreported());
    CHECK_FALSE(tracker.on_received(4U, true, Ecn::NotEct, 0U, kRfcRule)); // a copy changes nothing
    CHECK_FALSE(tracker.awaited_unreported());
    CHECK(tracker.on_received(6U, true, Ecn::NotEct, 0U, kRfcRule));
    CHECK(tracker.awaited_unreported());
    tracker.reset(QuicSpace::Application);
    CHECK_FALSE(tracker.awaited_unreported());
}

TEST_CASE("quic recovery: the RTT estimator follows RFC 9002 section 5", "[net][quic][recovery]")
{
    QuicRtt rtt;
    CHECK(rtt.smoothed_ns == kQuicInitialRttNs);
    CHECK(rtt.variance_ns == kQuicInitialRttNs / 2U);
    CHECK(rtt.probe_base_ns() == kQuicInitialRttNs * 3U);
    rtt.sample(100U * kMs, 40U * kMs, false, kMaxAckDelay, 7U);
    CHECK(rtt.min_ns == 100U * kMs); // the first sample ignores the delay
    CHECK(rtt.smoothed_ns == 100U * kMs);
    CHECK(rtt.variance_ns == 50U * kMs);
    CHECK(rtt.first_sample_ns == 7U);

    rtt.sample(120U * kMs, 10U * kMs, false, kMaxAckDelay, 8U); // adjusted 110 ms
    CHECK(rtt.variance_ns == 40U * kMs);
    CHECK(rtt.smoothed_ns == 101250000U);
    CHECK(rtt.first_sample_ns == 7U);

    QuicRtt below = rtt;
    below.sample(105U * kMs, 10U * kMs, false, kMaxAckDelay, 9U); // 105 - 10 would pass under min_rtt: kept
    CHECK(below.smoothed_ns == (7U * 101250000U + 105U * kMs) / 8U);

    QuicRtt open = rtt;
    open.sample(200U * kMs, 50U * kMs, false, kMaxAckDelay, 9U); // not capped before confirmation: adjusted 150
    CHECK(open.smoothed_ns == (7U * 101250000U + 150U * kMs) / 8U);
    QuicRtt capped = rtt;
    capped.sample(200U * kMs, 50U * kMs, true, kMaxAckDelay, 9U); // capped at max_ack_delay: adjusted 175
    CHECK(capped.smoothed_ns == (7U * 101250000U + 175U * kMs) / 8U);
    CHECK(capped.min_ns == 100U * kMs);
    capped.sample(80U * kMs, 0U, true, kMaxAckDelay, 10U);
    CHECK(capped.min_ns == 80U * kMs);

    // A renewing sample (a path's RTT refresh) replaces the stale estimate as a first sample does, with its delay
    // taken off and the minimum kept; one under the minimum takes it, its delay then kept.
    QuicRtt renewed = rtt;
    renewed.sample(160U * kMs, 20U * kMs, true, kMaxAckDelay, 11U, true);
    CHECK(renewed.smoothed_ns == 140U * kMs);
    CHECK(renewed.variance_ns == 70U * kMs);
    CHECK(renewed.min_ns == 100U * kMs);
    CHECK(renewed.first_sample_ns == 7U);
    renewed.sample(60U * kMs, 20U * kMs, true, kMaxAckDelay, 12U, true);
    CHECK(renewed.min_ns == 60U * kMs);
    CHECK(renewed.smoothed_ns == 60U * kMs);
    CHECK(renewed.variance_ns == 30U * kMs);
}

TEST_CASE("quic recovery: an RTT sample needs the largest newly acknowledged and an ack-eliciting packet",
          "[net][quic][recovery]")
{
    Fixture f;
    f.send(QuicSpace::Initial, 0U, 0U);
    f.send(QuicSpace::Initial, 1U, 10U * kMs, false);
    const QuicAckOutcome only_ack = f.ack(QuicSpace::Initial, 1U, 1U, 50U * kMs);
    CHECK(only_ack.acked_packets == 1U);
    CHECK_FALSE(only_ack.rtt_sampled); // the largest is not ack-eliciting
    const QuicAckOutcome again = f.ack(QuicSpace::Initial, 0U, 1U, 60U * kMs);
    CHECK(again.acked_packets == 1U);
    CHECK_FALSE(again.rtt_sampled); // the largest was not newly acknowledged
    CHECK_FALSE(f.recovery.rtt().sampled());

    f.send(QuicSpace::Initial, 2U, 100U * kMs);
    const QuicAckOutcome sampled = f.ack(QuicSpace::Initial, 2U, 2U, 130U * kMs, 1000U);
    CHECK(sampled.rtt_sampled);
    CHECK(f.recovery.rtt().latest_ns == 30U * kMs);
    CHECK(f.recovery.rtt().first_sample_ns == 130U * kMs);
    const QuicAckOutcome stale = f.ack(QuicSpace::Initial, 0U, 2U, 140U * kMs);
    CHECK(stale.acked_packets == 0U); // nothing new: no sample, no events
    CHECK(f.events.of('a') == 3U);
}

TEST_CASE("quic recovery: the ACK delay per space (ignored in Initial, exponent 3 in Handshake, the peer's after)",
          "[net][quic][recovery]")
{
    for (const QuicSpace space : {QuicSpace::Initial, QuicSpace::Handshake, QuicSpace::Application})
    {
        Fixture f(QuicSide::Server);
        f.recovery.set_peer_parameters(kMaxAckDelay, 0U, 0U);
        f.send(space, 0U, 0U);
        REQUIRE(f.ack(space, 0U, 0U, 100U * kMs).rtt_sampled);
        f.send(space, 1U, 200U * kMs);
        REQUIRE(f.ack(space, 1U, 1U, 330U * kMs, 2500U).rtt_sampled); // 2.5 ms raw at exponent 0, 20 ms at 3
        u64 adjusted = 130U * kMs;
        if (space == QuicSpace::Handshake)
        {
            adjusted -= 20U * kMs;
        }
        else if (space == QuicSpace::Application)
        {
            adjusted -= 2500U * 1000U;
        }
        CHECK(f.recovery.rtt().smoothed_ns == (7U * 100U * kMs + adjusted) / 8U);
    }
}

TEST_CASE("quic recovery: acknowledging a number never sent is a protocol violation", "[net][quic][recovery]")
{
    Fixture f;
    f.send(QuicSpace::Application, 0U, 0U);
    f.send(QuicSpace::Application, 1U, 0U);
    f.send(QuicSpace::Application, 3U, 0U); // 2 skipped (RFC 9000 section 21.4)
    const u64 in_flight = f.recovery.bytes_in_flight();
    CHECK(f.ack(QuicSpace::Application, 0U, 4U, kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 2U, 3U, kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.recovery.bytes_in_flight() == in_flight);
    CHECK(f.recovery.largest_acked(QuicSpace::Application) == kQuicNoPacket);
    CHECK(f.events.count == 0U);

    const QuicAckRange split[2] = {{3U, 3U}, {0U, 1U}};
    const AckFrame around(ConstSpan<QuicAckRange>(split, 2U));
    const QuicAckOutcome fine = f.recovery.on_ack(QuicSpace::Application, around.ack(), kMs, f.events);
    CHECK(fine.error == QuicRecoveryError::None);
    CHECK(fine.acked_packets == 3U);
    CHECK(f.recovery.bytes_in_flight() == 0U);
    // Past the last number sent stays refused once everything held has settled.
    CHECK(f.ack(QuicSpace::Application, 4U, 4U, kMs).error == QuicRecoveryError::AckOfUnsent);
}

TEST_CASE("quic recovery: loss by the packet threshold, then by the time threshold", "[net][quic][recovery]")
{
    Fixture f;
    f.confirmed_with_rtt(100U * kMs); // srtt 100 ms: the loss delay is 112.5 ms
    for (u64 n = 1U; n <= 5U; ++n)
    {
        f.send(QuicSpace::Application, n, 200U * kMs + n * kMs);
    }
    const QuicAckOutcome out = f.ack(QuicSpace::Application, 5U, 5U, 300U * kMs);
    CHECK(out.lost.packets == 2U); // 1 and 2: three or more below the largest acknowledged
    CHECK(out.lost.bytes == 2U * 1200U);
    CHECK(out.lost.newest_sent_ns == 202U * kMs);
    CHECK_FALSE(out.lost.persistent_congestion);
    // Lost before acknowledged (appendix A.7).
    REQUIRE(f.events.count == 4U);
    CHECK(f.events.kinds[1] == 'l');
    CHECK(f.events.kinds[2] == 'l');
    CHECK(f.events.kinds[3] == 'a');
    CHECK(f.events.numbers[3] == 5U);
    // 3 and 4 wait for the time threshold: 9/8 of max(srtt, latest_rtt) after they were sent.
    const u64 loss_delay = f.recovery.rtt().smoothed_ns * 9U / 8U;
    const u64 due        = 203U * kMs + loss_delay;
    CHECK(f.recovery.loss_timer_ns() == due);
    CHECK(f.recovery.on_timeout(due - 1U, f.events).kind == QuicTimeoutKind::None);
    const QuicTimeout timeout = f.recovery.on_timeout(due, f.events);
    CHECK(timeout.kind == QuicTimeoutKind::Loss);
    CHECK(timeout.space == QuicSpace::Application);
    CHECK(timeout.lost.packets == 1U); // 3 now; 4 a millisecond later
    CHECK(f.recovery.loss_timer_ns() == 204U * kMs + loss_delay);
    CHECK(f.recovery.pto_count() == 0U);
    // A late acknowledgement of a packet declared lost settles nothing more.
    CHECK(f.ack(QuicSpace::Application, 1U, 1U, due).acked_packets == 0U);
}

TEST_CASE("quic recovery: a late acknowledgement shows a spurious loss and raises the packet threshold",
          "[net][quic][recovery]")
{
    Fixture f;
    f.confirmed_with_rtt(100U * kMs);
    // Packet 1 carries an ACK frame of the Application space's received numbers.
    CHECK(f.recovery.on_received(QuicSpace::Application, 0U, true, Ecn::NotEct, 0U));
    CHECK(f.recovery.on_received(QuicSpace::Application, 2U, true, Ecn::NotEct, 0U));
    u8                 room[64];
    const QuicAckWrite written = f.recovery.write_ack(QuicSpace::Application, Span<u8>(room, sizeof(room)), kMs);
    REQUIRE(written.largest == 2U);
    CHECK(f.recovery.on_received(QuicSpace::Application, 4U, true, Ecn::NotEct, 2U * kMs));
    QuicSentPacket carrier = packet(1U, 201U * kMs);
    carrier.carried_ack    = written.largest;
    REQUIRE(f.recovery.on_sent(QuicSpace::Application, carrier, f.events) == QuicRecoveryError::None);
    for (u64 n = 2U; n <= 5U; ++n)
    {
        f.send(QuicSpace::Application, n, 200U * kMs + n * kMs, n != 2U); // 2 is neither eliciting nor in flight
    }
    REQUIRE(f.ack(QuicSpace::Application, 5U, 5U, 300U * kMs).lost.packets == 2U); // 1 and 2, by number
    const u64   in_flight = f.recovery.bytes_in_flight();
    const usize events    = f.events.count;

    const QuicAckOutcome late = f.ack(QuicSpace::Application, 1U, 2U, 301U * kMs);
    CHECK(late.error == QuicRecoveryError::None);
    CHECK(late.acked_packets == 0U);
    CHECK(late.spurious_packets == 2U);
    CHECK(late.spurious_bytes == 1200U); // packet 1's: 2 was not in flight
    CHECK(late.lost.packets == 0U);
    CHECK(late.rtt_sampled); // the frame's largest is newly acknowledged, and an ack-eliciting packet with it
    CHECK(f.recovery.rtt().latest_ns == 99U * kMs);
    CHECK(f.events.count == events); // its loss was reported; nothing more
    CHECK(f.events.spurious == 2U);  // but each is reported spurious, with when it was declared lost
    CHECK(f.events.spurious_bytes == 1200U);
    CHECK(f.events.spurious_lost_ns == 300U * kMs);
    CHECK(f.recovery.bytes_in_flight() == in_flight);
    CHECK(f.recovery.packet_threshold() == 5U); // 5 - 1 + 1: the reordering seen
    CHECK(f.recovery.reorder_steps() == 0U);    // declared by number alone
    CHECK(same_ranges(f.recovery.received(QuicSpace::Application).ranges(), {{4U, 4U}}));
    // Once is all: the same acknowledgement again is nothing new.
    const QuicAckOutcome again = f.ack(QuicSpace::Application, 1U, 2U, 302U * kMs);
    CHECK(again.spurious_packets == 0U);
    CHECK(again.acked_packets == 0U);
    CHECK(f.events.spurious == 2U);

    // The raised threshold declares 6 and 7 lost where three would have declared four.
    REQUIRE(f.ack(QuicSpace::Application, 3U, 4U, 303U * kMs).acked_packets == 2U);
    for (u64 n = 6U; n <= 12U; ++n)
    {
        f.send(QuicSpace::Application, n, 400U * kMs + n * kMs);
    }
    const QuicAckOutcome next = f.ack(QuicSpace::Application, 12U, 12U, 420U * kMs);
    CHECK(next.lost.packets == 2U);
    CHECK(next.spurious_packets == 0U);
}

TEST_CASE("quic recovery: the reordering is measured from the largest acknowledged before the frame",
          "[net][quic][recovery]")
{
    Fixture f;
    f.confirmed_with_rtt(100U * kMs);
    for (u64 n = 1U; n <= 6U; ++n)
    {
        f.send(QuicSpace::Application, n, 200U * kMs + n * kMs);
    }
    REQUIRE(f.ack(QuicSpace::Application, 5U, 5U, 300U * kMs).lost.packets == 2U);
    // One frame acknowledges 6, newer than any before, and the lost 1: 1 arrived after 5 was acknowledged.
    const QuicAckRange   ranges[] = {{6U, 6U}, {1U, 1U}};
    const AckFrame       frame(ConstSpan<QuicAckRange>(ranges, 2U));
    const QuicAckOutcome out = f.recovery.on_ack(QuicSpace::Application, frame.ack(), 301U * kMs, f.events);
    CHECK(out.acked_packets == 1U);
    CHECK(out.spurious_packets == 1U);
    CHECK(f.recovery.packet_threshold() == 5U); // 5 - 1 + 1, not 6 - 1 + 1
    CHECK(f.recovery.largest_acked(QuicSpace::Application) == 6U);
}

TEST_CASE("quic recovery: a lost packet waits one probe period for a late acknowledgement or until its slot is needed",
          "[net][quic][recovery]")
{
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicSentEntry application[4];
    QuicRecovery  recovery(QuicRecoveryConfig{QuicSide::Server}, Span<QuicSentEntry>(initial, 1U),
                           Span<QuicSentEntry>(handshake, 1U), Span<QuicSentEntry>(application, 4U));
    Events        events;
    for (u64 n = 0U; n < 4U; ++n)
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(n, 0U), events) == QuicRecoveryError::None);
    }
    REQUIRE(recovery.on_ack(QuicSpace::Application, ack_of(3U, 3U).ack(), 10U * kMs, events).lost.packets == 1U);
    const u64 period = recovery.probe_period_ns(QuicSpace::Application);
    CHECK(period == 55U * kMs); // srtt 10 + 4 rttvar 20 + max_ack_delay 25
    // Full, but the lost packet's slot is free to take.
    CHECK(recovery.can_send(QuicSpace::Application));

    SECTION("an acknowledgement at the end of the period is spurious")
    {
        const QuicAckOutcome late =
            recovery.on_ack(QuicSpace::Application, ack_of(0U, 0U).ack(), 10U * kMs + period, events);
        CHECK(late.spurious_packets == 1U);
        CHECK(recovery.packet_threshold() == 4U);
    }
    SECTION("past it, the packet is no longer held")
    {
        const QuicAckOutcome late =
            recovery.on_ack(QuicSpace::Application, ack_of(0U, 1U).ack(), 10U * kMs + period + 1U, events);
        CHECK(late.error == QuicRecoveryError::None);
        CHECK(late.spurious_packets == 0U);
        CHECK(late.acked_packets == 1U);
        CHECK(recovery.packet_threshold() == kQuicPacketThreshold);
    }
    SECTION("a send takes only the slot it needs")
    {
        REQUIRE(recovery.on_timeout(recovery.loss_timer_ns(), events).lost.packets == 2U); // 1 and 2, by time
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(4U, 12U * kMs), events) == QuicRecoveryError::None);
        CHECK(recovery.on_ack(QuicSpace::Application, ack_of(1U, 2U).ack(), 13U * kMs, events).spurious_packets == 2U);
        CHECK(recovery.on_ack(QuicSpace::Application, ack_of(0U, 0U).ack(), 13U * kMs, events).spurious_packets == 0U);
    }
    SECTION("a send takes the slot; the late acknowledgement then names a number older than any held")
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(4U, 20U * kMs), events) == QuicRecoveryError::None);
        CHECK_FALSE(recovery.can_send(QuicSpace::Application));
        const QuicAckOutcome late = recovery.on_ack(QuicSpace::Application, ack_of(0U, 0U).ack(), 21U * kMs, events);
        CHECK(late.error == QuicRecoveryError::None);
        CHECK(late.spurious_packets == 0U);
        CHECK(recovery.packet_threshold() == kQuicPacketThreshold);
    }
}

namespace
{
// One round trip of a time-threshold loss: `a` and `b` sent together, `b` acknowledged after 100 ms, `a` declared
// lost by the loss timer, then acknowledged 1 ms later.
struct TimeRounds
{
    Fixture f;
    u64     next = 1U;
    u64     now  = 1000U * kMs;

    TimeRounds() { f.confirmed_with_rtt(100U * kMs); }

    QuicAckOutcome round(bool acknowledge_late = true)
    {
        const u64 a = next++;
        const u64 b = next++;
        f.send(QuicSpace::Application, a, now);
        f.send(QuicSpace::Application, b, now);
        REQUIRE(f.ack(QuicSpace::Application, b, b, now + 100U * kMs).lost.packets == 0U);
        const u64 due = f.recovery.loss_timer_ns();
        REQUIRE(f.recovery.on_timeout(due, f.events).lost.packets == 1U);
        now = due + kMs;
        QuicAckOutcome late;
        if (acknowledge_late)
        {
            late = f.ack(QuicSpace::Application, a, a, now);
        }
        now += kMs;
        return late;
    }
    // max(9/8 max(smoothed, latest) + min(steps * min_rtt / 4, smoothed), 1 ms), worked from the estimate.
    [[nodiscard]] u64 expected_delay() const
    {
        const QuicRtt& rtt    = f.recovery.rtt();
        const u64      worst  = (rtt.latest_ns > rtt.smoothed_ns) ? rtt.latest_ns : rtt.smoothed_ns;
        const u64      steps  = f.recovery.reorder_steps();
        const u64      window = (steps * (rtt.min_ns / 4U) < rtt.smoothed_ns) ? steps * (rtt.min_ns / 4U)
                                                                              : rtt.smoothed_ns;
        return worst * 9U / 8U + window;
    }
};
} // namespace

TEST_CASE("quic recovery: spurious losses by time widen the window a quarter of min_rtt a round trip",
          "[net][quic][recovery]")
{
    TimeRounds rounds;
    CHECK(rounds.f.recovery.loss_delay_ns() == rounds.expected_delay());
    const QuicAckOutcome first = rounds.round();
    CHECK(first.spurious_packets == 1U);
    CHECK(rounds.f.recovery.reorder_steps() == 1U);
    CHECK(rounds.f.recovery.packet_threshold() == kQuicPacketThreshold); // a reordering of two
    CHECK(rounds.f.recovery.rtt().min_ns == 100U * kMs);
    CHECK(rounds.f.recovery.loss_delay_ns() == rounds.expected_delay());
    CHECK(rounds.f.recovery.loss_delay_ns() ==
          max_of(rounds.f.recovery.rtt().latest_ns, rounds.f.recovery.rtt().smoothed_ns) * 9U / 8U + 25U * kMs);

    // Two losses of one round trip, acknowledged in two frames, take one step.
    Fixture& f = rounds.f;
    const u64 a1 = rounds.next++;
    const u64 a2 = rounds.next++;
    const u64 b  = rounds.next++;
    f.send(QuicSpace::Application, a1, rounds.now);
    f.send(QuicSpace::Application, a2, rounds.now);
    f.send(QuicSpace::Application, b, rounds.now);
    REQUIRE(f.ack(QuicSpace::Application, b, b, rounds.now + 100U * kMs).lost.packets == 0U);
    const u64 due = f.recovery.loss_timer_ns();
    REQUIRE(f.recovery.on_timeout(due, f.events).lost.packets == 2U);
    CHECK(f.ack(QuicSpace::Application, a1, a1, due + kMs).spurious_packets == 1U);
    CHECK(f.recovery.reorder_steps() == 2U);
    CHECK(f.ack(QuicSpace::Application, a2, a2, due + 2U * kMs).spurious_packets == 1U);
    CHECK(f.recovery.reorder_steps() == 2U); // the round has not ended: nothing sent after the step is acknowledged
    rounds.now = due + 3U * kMs;
    CHECK(rounds.round().spurious_packets == 1U);
    CHECK(f.recovery.reorder_steps() == 3U);
}

TEST_CASE("quic recovery: a peer faking reordering cannot push either threshold past its cap",
          "[net][quic][recovery]")
{
    SECTION("the packet threshold")
    {
        Fixture f;
        f.confirmed_with_rtt(100U * kMs);
        for (u64 n = 1U; n <= 40U; ++n)
        {
            f.send(QuicSpace::Application, n, 200U * kMs);
        }
        REQUIRE(f.ack(QuicSpace::Application, 40U, 40U, 300U * kMs).lost.packets == 37U);
        CHECK(f.ack(QuicSpace::Application, 1U, 1U, 301U * kMs).spurious_packets == 1U);
        CHECK(f.recovery.packet_threshold() == kQuicMaxPacketThreshold); // a reordering of 40, capped
    }
    SECTION("the time threshold's window")
    {
        TimeRounds rounds;
        for (u32 i = 0U; i < kQuicMaxReorderSteps + 5U; ++i)
        {
            REQUIRE(rounds.round().spurious_packets == 1U);
        }
        CHECK(rounds.f.recovery.reorder_steps() == kQuicMaxReorderSteps);
        const QuicRtt& rtt = rounds.f.recovery.rtt();
        CHECK(rounds.f.recovery.loss_delay_ns() == max_of(rtt.latest_ns, rtt.smoothed_ns) * 9U / 8U + rtt.smoothed_ns);
    }
}

TEST_CASE("quic recovery: the raised thresholds return to RFC 9002's after 16 loss detections with no spurious loss",
          "[net][quic][recovery]")
{
    TimeRounds rounds;
    REQUIRE(rounds.round().spurious_packets == 1U);
    REQUIRE(rounds.f.recovery.reorder_steps() == 1U);
    // A reordering of five raises the packet threshold too: n and n + 1 lost by number, then acknowledged.
    Fixture&  f = rounds.f;
    const u64 n = rounds.next;
    for (u64 i = 0U; i < 5U; ++i)
    {
        f.send(QuicSpace::Application, n + i, rounds.now);
    }
    rounds.next += 5U;
    REQUIRE(f.ack(QuicSpace::Application, n + 4U, n + 4U, rounds.now + 100U * kMs).lost.packets == 2U);
    REQUIRE(f.ack(QuicSpace::Application, n, n + 3U, rounds.now + 101U * kMs).spurious_packets == 2U);
    REQUIRE(f.recovery.packet_threshold() == 5U);
    rounds.now += 102U * kMs;
    for (u32 i = 1U; i < kQuicReorderPersist; ++i)
    {
        rounds.round(false); // a loss nobody acknowledges later
    }
    CHECK(rounds.f.recovery.reorder_steps() == 1U);
    CHECK(rounds.f.recovery.packet_threshold() == 5U);
    rounds.round(false);
    CHECK(rounds.f.recovery.reorder_steps() == 0U);
    CHECK(rounds.f.recovery.packet_threshold() == kQuicPacketThreshold);
    CHECK(rounds.f.recovery.loss_delay_ns() == rounds.expected_delay());
}

TEST_CASE("quic recovery: the probe timeout, its backoff and its reset", "[net][quic][recovery]")
{
    Fixture f;
    f.recovery.set_peer_parameters(kMaxAckDelay, 3U, 0U);
    f.confirmed_with_rtt(100U * kMs); // srtt 100, rttvar 50: period 100 + 200 + 25 ms
    f.send(QuicSpace::Application, 1U, 500U * kMs);
    const u64 period = 325U * kMs;
    CHECK(f.recovery.probe_period_ns(QuicSpace::Application) == period);
    CHECK(f.recovery.loss_timer_ns() == 500U * kMs + period);
    const QuicTimeout first = f.recovery.on_timeout(500U * kMs + period, f.events);
    CHECK(first.kind == QuicTimeoutKind::Probe);
    CHECK(first.space == QuicSpace::Application);
    CHECK(first.probes == 2U);
    CHECK(first.lost.packets == 0U); // a timeout declares nothing lost
    CHECK(f.recovery.pto_count() == 1U);
    CHECK(f.recovery.loss_timer_ns() == 500U * kMs + 2U * period); // doubled, still from the last sent
    f.send(QuicSpace::Application, 2U, 900U * kMs);
    CHECK(f.recovery.loss_timer_ns() == 900U * kMs + 2U * period);
    CHECK(f.ack(QuicSpace::Application, 2U, 2U, 1000U * kMs).acked_packets == 1U);
    CHECK(f.recovery.pto_count() == 0U);
}

TEST_CASE("quic recovery: an acknowledgement of ACK-only packets alone keeps the probe timeout's backoff, an "
          "ack-eliciting packet's resets it",
          "[net][quic][recovery][net-path]")
{
    // An ACK-only packet's acknowledgement may wait any time (RFC 9000 section 13.2.1): one sent before the path went
    // dark and reported after the probe timeout says nothing of the path now. Under a held rule that wrote fewer ACK
    // frames, a multipath server took its dark path for carrying again on one and moved its PATH_ACKs back into the
    // dark (2026-12-05).
    Fixture f;
    f.recovery.set_peer_parameters(kMaxAckDelay, 3U, 0U);
    f.confirmed_with_rtt(100U * kMs);
    f.send(QuicSpace::Application, 1U, 500U * kMs, false); // ACK-only
    f.send(QuicSpace::Application, 2U, 500U * kMs);
    const u64 period = 325U * kMs;
    REQUIRE(f.recovery.on_timeout(500U * kMs + period, f.events).kind == QuicTimeoutKind::Probe);
    REQUIRE(f.recovery.pto_count() == 1U);
    const u64 carried = f.recovery.carried_ns();
    REQUIRE(carried < 500U * kMs);
    CHECK(f.ack(QuicSpace::Application, 1U, 1U, 900U * kMs).acked_packets == 1U);
    CHECK(f.recovery.pto_count() == 1U);
    CHECK(f.recovery.loss_timer_ns() == 500U * kMs + 2U * period); // the backoff holds
    CHECK(f.recovery.carried_ns() == carried); // nor does it show the path carried later (multipath's rank)
    f.send(QuicSpace::Application, 3U, 950U * kMs, false);
    f.send(QuicSpace::Application, 4U, 960U * kMs); // the probe
    CHECK(f.ack(QuicSpace::Application, 3U, 4U, 1000U * kMs).acked_packets == 2U);
    CHECK(f.recovery.pto_count() == 0U);
    CHECK(f.recovery.carried_ns() == 960U * kMs); // the ack-eliciting one's sending
    // An older packet's acknowledgement after a newer one's leaves it.
    f.send(QuicSpace::Application, 5U, 1010U * kMs);
    f.send(QuicSpace::Application, 6U, 1020U * kMs);
    CHECK(f.ack(QuicSpace::Application, 6U, 6U, 1060U * kMs).acked_packets == 1U);
    CHECK(f.recovery.carried_ns() == 1020U * kMs);
    CHECK(f.ack(QuicSpace::Application, 5U, 6U, 1070U * kMs).acked_packets == 1U);
    CHECK(f.recovery.carried_ns() == 1020U * kMs);
}

TEST_CASE("quic recovery: a probe timeout served late probes once, as if it had fired on time",
          "[net][quic][recovery][net-path]")
{
    for (const QuicSpace space : {QuicSpace::Handshake, QuicSpace::Application})
    {
        INFO("space " << static_cast<int>(space));
        Fixture f;
        f.recovery.set_peer_parameters(kMaxAckDelay, 3U, 0U);
        f.confirmed_with_rtt(100U * kMs);
        f.recovery.set_handshake_keys(100U * kMs);
        f.send(space, 1U, 500U * kMs);
        const u64 period = f.recovery.probe_period_ns(space);
        // A host that served the timer 5 s late (a suspended process, a stalled loop) gets one timeout, the next a
        // period on (the doubled period less the one it waited), where counting from the packet would fire four more
        // at once.
        const u64 late = 500U * kMs + period + 5000U * kMs;
        const QuicTimeout first = f.recovery.on_timeout(late, f.events);
        CHECK(first.kind == QuicTimeoutKind::Probe);
        CHECK(first.space == space);
        CHECK(f.recovery.pto_count() == 1U);
        CHECK(f.recovery.loss_timer_ns() == late + period);
        CHECK(f.recovery.on_timeout(late, f.events).kind == QuicTimeoutKind::None);
        CHECK(f.recovery.pto_count() == 1U);
    }
}

TEST_CASE("quic recovery: the Application space's probe timeout waits for confirmation", "[net][quic][recovery]")
{
    Fixture f(QuicSide::Server);
    f.send(QuicSpace::Application, 0U, 0U);
    CHECK(f.recovery.loss_timer_ns() == kNeverNs);
    f.send(QuicSpace::Handshake, 0U, 30U * kMs);
    CHECK(f.recovery.loss_timer_ns() == 30U * kMs + 3U * kQuicInitialRttNs); // no max_ack_delay outside Application
    f.recovery.confirm_handshake(20U * kMs);
    CHECK(f.recovery.loss_timer_ns() == 3U * kQuicInitialRttNs + kMaxAckDelay); // the earlier Application packet
}

TEST_CASE("quic recovery: a client's anti-deadlock probe before the server validated it", "[net][quic][recovery]")
{
    Fixture f;
    f.send(QuicSpace::Initial, 0U, 0U);
    REQUIRE(f.ack(QuicSpace::Initial, 0U, 0U, 100U * kMs).acked_packets == 1U);
    CHECK(f.recovery.bytes_in_flight() == 0U);
    const u64 period = f.recovery.probe_period_ns(QuicSpace::Initial);
    CHECK(f.recovery.loss_timer_ns() == 100U * kMs + period); // nothing in flight, yet armed
    f.send(QuicSpace::Initial, 1U, 150U * kMs, false);          // an ACK-only packet moves no timer
    CHECK(f.recovery.loss_timer_ns() == 100U * kMs + period);
    const QuicTimeout first = f.recovery.on_timeout(100U * kMs + period, f.events);
    CHECK(first.kind == QuicTimeoutKind::AntiDeadlock);
    CHECK(first.space == QuicSpace::Initial); // a padded Initial
    CHECK(first.probes == 1U);
    f.recovery.set_handshake_keys(100U * kMs + period);
    const u64   later  = f.recovery.loss_timer_ns();
    const QuicTimeout second = f.recovery.on_timeout(later, f.events);
    CHECK(second.kind == QuicTimeoutKind::AntiDeadlock);
    CHECK(second.space == QuicSpace::Handshake);
    CHECK(f.recovery.pto_count() == 2U);
    // An ACK in a Handshake packet: the server has validated the client, which then waits.
    f.send(QuicSpace::Handshake, 0U, later);
    REQUIRE(f.ack(QuicSpace::Handshake, 0U, 0U, later + kMs).acked_packets == 1U);
    CHECK(f.recovery.pto_count() == 0U);
    CHECK(f.recovery.loss_timer_ns() == kNeverNs);
}

TEST_CASE("quic recovery: a server blocked by the amplification limit waits for a datagram",
          "[net][quic][recovery]")
{
    Fixture f(QuicSide::Server);
    f.send(QuicSpace::Initial, 0U, 0U);
    const u64 armed = f.recovery.loss_timer_ns();
    CHECK(armed == 3U * kQuicInitialRttNs);
    f.recovery.set_amplification_blocked(true, kMs);
    CHECK(f.recovery.loss_timer_ns() == kNeverNs);
    CHECK(f.recovery.on_timeout(armed, f.events).kind == QuicTimeoutKind::None);
    f.recovery.set_amplification_blocked(false, armed + kMs); // already due (appendix A.6)
    CHECK(f.recovery.loss_timer_ns() == armed);
    CHECK(f.recovery.on_timeout(armed + kMs, f.events).kind == QuicTimeoutKind::Probe);
}

TEST_CASE("quic recovery: discarding keys drops the space's packets from flight (RFC 9002 6.4)",
          "[net][quic][recovery]")
{
    Fixture f;
    f.send(QuicSpace::Initial, 0U, 0U);
    f.send(QuicSpace::Initial, 1U, 0U);
    f.send(QuicSpace::Handshake, 0U, kMs);
    CHECK(f.recovery.on_received(QuicSpace::Initial, 0U, true, Ecn::NotEct, 0U));
    REQUIRE(f.recovery.on_timeout(f.recovery.loss_timer_ns(), f.events).kind == QuicTimeoutKind::Probe);
    CHECK(f.recovery.pto_count() == 1U);
    REQUIRE(f.recovery.discard(QuicSpace::Initial, 2U * kMs, f.events));
    CHECK(f.events.of('d') == 2U);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK(f.recovery.pto_count() == 0U);
    CHECK(f.recovery.ack_deadline_ns(QuicSpace::Initial) == kNeverNs);
    CHECK(f.recovery.received(QuicSpace::Initial).ranges().empty());
    CHECK_FALSE(f.recovery.can_send(QuicSpace::Initial));
    CHECK(f.recovery.on_sent(QuicSpace::Initial, packet(2U, 0U), f.events) == QuicRecoveryError::Discarded);
    CHECK(f.ack(QuicSpace::Initial, 0U, 0U, 3U * kMs).error == QuicRecoveryError::Discarded);
    CHECK_FALSE(f.recovery.on_received(QuicSpace::Initial, 1U, true, Ecn::NotEct, 0U));
    u8 room[32];
    CHECK(f.recovery.write_ack(QuicSpace::Initial, Span<u8>(room, sizeof(room)), 0U).bytes == 0U);
    CHECK(f.recovery.loss_timer_ns() == kMs + 3U * kQuicInitialRttNs); // the Handshake packet
    CHECK_FALSE(f.recovery.discard(QuicSpace::Application, 0U, f.events));
}

TEST_CASE("quic recovery: a Retry starts recovery over, numbers continue and the first flight sets the RTT",
          "[net][quic][recovery]")
{
    SECTION("the first flight's time to the Retry is the initial estimate")
    {
        Fixture f;
        f.send(QuicSpace::Initial, 0U, kMs);
        f.send(QuicSpace::Initial, 1U, kMs);
        f.recovery.retry(31U * kMs, f.events);
        CHECK(f.events.of('d') == 2U);
        CHECK(f.events.of('l') == 0U); // no congestion signal (RFC 9002 section 6.3)
        CHECK(f.recovery.bytes_in_flight() == 0U);
        CHECK(f.recovery.rtt().smoothed_ns == 30U * kMs);
        CHECK(f.recovery.rtt().variance_ns == 15U * kMs);
        CHECK_FALSE(f.recovery.rtt().sampled()); // no sample: min_rtt waits for a real one
        // Nothing in flight: the client's anti-deadlock timer, from now with the new estimate (appendix A.8).
        CHECK(f.recovery.loss_timer_ns() == 31U * kMs + 30U * kMs + 4U * 15U * kMs);
        CHECK(f.recovery.can_send(QuicSpace::Initial));
        CHECK(f.recovery.on_sent(QuicSpace::Initial, packet(1U, 31U * kMs), f.events) == QuicRecoveryError::BadNumber);
        f.send(QuicSpace::Initial, 2U, 31U * kMs);
        CHECK(f.recovery.loss_timer_ns() == 31U * kMs + 30U * kMs + 4U * 15U * kMs); // the new estimate's PTO
        CHECK(f.ack(QuicSpace::Initial, 2U, 2U, 51U * kMs).rtt_sampled);
        CHECK(f.recovery.rtt().min_ns == 20U * kMs);
    }
    SECTION("after a probe the estimate stays the default, and the probe count resets")
    {
        Fixture f;
        f.send(QuicSpace::Initial, 0U, 0U);
        REQUIRE(f.recovery.on_timeout(f.recovery.loss_timer_ns(), f.events).kind == QuicTimeoutKind::Probe);
        f.send(QuicSpace::Initial, 1U, 3U * kQuicInitialRttNs);
        f.recovery.retry(3U * kQuicInitialRttNs + 5U * kMs, f.events);
        CHECK(f.events.of('d') == 2U);
        CHECK(f.recovery.pto_count() == 0U);
        CHECK(f.recovery.rtt().smoothed_ns == kQuicInitialRttNs);
    }
    SECTION("a Retry before anything was sent changes nothing but the timers")
    {
        Fixture f;
        f.recovery.retry(5U * kMs, f.events);
        CHECK(f.events.count == 0U);
        CHECK(f.recovery.rtt().smoothed_ns == kQuicInitialRttNs);
        f.send(QuicSpace::Initial, 0U, 5U * kMs);
    }
}

TEST_CASE("quic recovery: persistent congestion needs a span, no acknowledgement between and an RTT sample",
          "[net][quic][recovery]")
{
    const auto run = [](bool ack_between, u64 spacing)
    {
        Fixture f;
        f.confirmed_with_rtt(10U * kMs);
        const u64 start = 20U * kMs;
        for (u64 n = 1U; n <= 4U; ++n)
        {
            f.send(QuicSpace::Application, n, start + (n - 1U) * spacing);
        }
        f.send(QuicSpace::Application, 8U, start + 4U * spacing);
        // One ACK frame for 8 alone, or for 8 and 2: the same RTT sample either way.
        const QuicAckRange ranges[2] = {{8U, 8U}, {2U, 2U}};
        const AckFrame     frame(ConstSpan<QuicAckRange>(ranges, ack_between ? 2U : 1U));
        return f.recovery.on_ack(QuicSpace::Application, frame.ack(), start + 4U * spacing + kMs, f.events).lost;
    };
    Fixture probe;
    probe.confirmed_with_rtt(10U * kMs);
    const u64 duration = probe.recovery.persistent_congestion_ns();
    CHECK(duration == (10U * kMs + 20U * kMs + kMaxAckDelay) * 3U);

    const QuicLoss wide = run(false, duration / 2U);
    CHECK(wide.packets == 4U);
    CHECK(wide.persistent_congestion); // 1 to 4 span 1.5 durations
    const QuicLoss split = run(true, duration / 2U);
    CHECK(split.packets == 3U);
    CHECK_FALSE(split.persistent_congestion); // 2 acknowledged between: 1 alone, 3 to 4 too short
    CHECK_FALSE(run(false, duration / 4U).persistent_congestion); // 0.75 durations

    // Packets sent before the first RTT sample never count.
    Fixture early;
    early.recovery.confirm_handshake(0U);
    early.send(QuicSpace::Application, 0U, 0U);
    early.send(QuicSpace::Application, 1U, 5U * kQuicInitialRttNs);
    early.send(QuicSpace::Application, 5U, 10U * kQuicInitialRttNs);
    const QuicAckOutcome out = early.ack(QuicSpace::Application, 5U, 5U, 10U * kQuicInitialRttNs + kMs);
    CHECK(out.lost.packets == 2U);
    CHECK_FALSE(out.lost.persistent_congestion);
}

TEST_CASE("quic recovery: an acknowledgement from an earlier frame still splits a run of lost packets",
          "[net][quic][recovery]")
{
    // The loss walk jumps the stretch an earlier frame acknowledged (QuicSentEntry::jump); the jump is that
    // acknowledgement between, and it ends the run as one in this frame does.
    const auto run = [](bool acked_earlier)
    {
        Fixture f;
        f.confirmed_with_rtt(10U * kMs);
        const u64 duration = f.recovery.persistent_congestion_ns();
        const u64 start = 20U * kMs;
        f.send(QuicSpace::Application, 1U, start);
        f.send(QuicSpace::Application, 2U, start + kMs);
        if (acked_earlier)
        {
            REQUIRE(f.ack(QuicSpace::Application, 2U, 2U, start + 2U * kMs).lost.packets == 0U);
        }
        f.send(QuicSpace::Application, 3U, start + duration);
        f.send(QuicSpace::Application, 4U, start + 2U * duration);
        f.send(QuicSpace::Application, 8U, start + 2U * duration + kMs);
        return f.ack(QuicSpace::Application, 8U, 8U, start + 2U * duration + 2U * kMs).lost;
    };
    const QuicLoss whole = run(false);
    CHECK(whole.packets == 4U);
    CHECK(whole.persistent_congestion);
    const QuicLoss split = run(true);
    CHECK(split.packets == 3U);
    CHECK_FALSE(split.persistent_congestion); // 1 alone, then 3 and 4 a single duration apart
}

TEST_CASE("quic recovery: packets a scheduled handover may take neither start nor end persistent congestion, and "
          "name the RTT samples they give",
          "[net][quic][recovery][handover]")
{
    // Packets 1 to 4 lost over 1.5 durations, those named `covered` sent in a handover (handover.hpp).
    const auto run = [](std::initializer_list<u64> covered)
    {
        Fixture f;
        f.confirmed_with_rtt(10U * kMs);
        const u64 spacing = f.recovery.persistent_congestion_ns() / 2U;
        const u64 start = 20U * kMs;
        for (u64 n = 1U; n <= 4U; ++n)
        {
            QuicSentPacket sent = packet(n, start + (n - 1U) * spacing);
            for (const u64 c : covered)
            {
                sent.handover = sent.handover || c == n;
            }
            REQUIRE(f.recovery.on_sent(QuicSpace::Application, sent, f.events) == QuicRecoveryError::None);
        }
        f.send(QuicSpace::Application, 8U, start + 4U * spacing);
        return f.ack(QuicSpace::Application, 8U, 8U, start + 4U * spacing + kMs).lost;
    };
    CHECK(run({}).persistent_congestion);
    const QuicLoss inside = run({1U, 2U, 3U, 4U});
    CHECK(inside.packets == 4U); // still lost, and resent
    CHECK_FALSE(inside.persistent_congestion);
    CHECK_FALSE(run({1U, 2U}).persistent_congestion); // 3 to 4 span 0.5 durations
    CHECK_FALSE(run({3U, 4U}).persistent_congestion); // 1 to 2 too
    CHECK(run({2U, 3U}).persistent_congestion);       // 1 and 4 still span 1.5: a handover breaks no run

    // The RTT sample of a covered packet is taken for the estimate and named.
    Fixture f;
    f.recovery.confirm_handshake(0U);
    QuicSentPacket covered = packet(0U, 0U);
    covered.handover = true;
    REQUIRE(f.recovery.on_sent(QuicSpace::Application, covered, f.events) == QuicRecoveryError::None);
    f.send(QuicSpace::Application, 1U, kMs);
    const QuicAckOutcome first = f.ack(QuicSpace::Application, 0U, 0U, 150U * kMs);
    CHECK(first.rtt_sampled);
    CHECK(first.rtt_handover);
    CHECK(f.recovery.rtt().latest_ns == 150U * kMs);
    const QuicAckOutcome second = f.ack(QuicSpace::Application, 1U, 1U, 160U * kMs);
    CHECK(second.rtt_sampled);
    CHECK_FALSE(second.rtt_handover);
}

TEST_CASE("quic recovery: an acknowledged packet that carried an ACK retires those ranges", "[net][quic][recovery]")
{
    Fixture f;
    for (u64 n = 0U; n < 6U; ++n)
    {
        CHECK(f.recovery.on_received(QuicSpace::Initial, n * 2U, true, Ecn::NotEct, n));
    }
    u8                 room[128];
    const QuicAckWrite written = f.recovery.write_ack(QuicSpace::Initial, Span<u8>(room, sizeof(room)), 10U);
    REQUIRE(written.bytes != 0U);
    CHECK(written.largest == 10U);
    QuicSentPacket carrier = packet(0U, 10U);
    carrier.carried_ack    = written.largest;
    REQUIRE(f.recovery.on_sent(QuicSpace::Initial, carrier, f.events) == QuicRecoveryError::None);
    CHECK(f.recovery.on_received(QuicSpace::Initial, 12U, true, Ecn::NotEct, 20U));
    REQUIRE(f.ack(QuicSpace::Initial, 0U, 0U, 30U).acked_packets == 1U);
    CHECK(same_ranges(f.recovery.received(QuicSpace::Initial).ranges(), {{12U, 12U}}));
}

TEST_CASE("quic recovery: data stops short of the entries kept for ACK-only packets and probes",
          "[net][quic][recovery]")
{
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicSentEntry application[4];
    QuicRecoveryConfig config{QuicSide::Server};
    config.reserved_entries = 2U;
    QuicRecovery recovery(config, Span<QuicSentEntry>(initial, 1U), Span<QuicSentEntry>(handshake, 1U),
                          Span<QuicSentEntry>(application, 4U));
    Events events;
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(0U, 0U), events) == QuicRecoveryError::None);
    CHECK(recovery.can_send_data(QuicSpace::Application));
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(1U, 1U), events) == QuicRecoveryError::None);
    CHECK_FALSE(recovery.can_send_data(QuicSpace::Application));
    CHECK(recovery.can_send(QuicSpace::Application));
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(2U, 2U), events) == QuicRecoveryError::None);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(3U, 3U), events) == QuicRecoveryError::None);
    CHECK_FALSE(recovery.can_send(QuicSpace::Application));
    // Settling the oldest three frees their entries, which gives data room again.
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(0U, 2U).ack(), kMs, events).acked_packets == 3U);
    CHECK(recovery.can_send_data(QuicSpace::Application));
}

TEST_CASE("quic recovery: an ACK-only packet gives its entry to the next packet that needs one",
          "[net][quic][recovery]")
{
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicSentEntry application[6];
    QuicRecoveryConfig config{QuicSide::Server};
    config.reserved_entries = 2U;
    QuicRecovery recovery(config, Span<QuicSentEntry>(initial, 1U), Span<QuicSentEntry>(handshake, 1U),
                          Span<QuicSentEntry>(application, 6U));
    recovery.confirm_handshake(0U);
    Events events;
    // ACK-only 0 and 1, a PING at 2, ACK-only 3, 5 after skipping 4, and 6: nothing acknowledges any of them.
    for (const u64 n : {0U, 1U, 2U, 3U, 5U, 6U})
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(n, n * kMs, n == 2U), events) ==
                QuicRecoveryError::None);
    }
    CHECK(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.can_send_data(QuicSpace::Application));
    // Each packet takes the oldest ACK-only entry, past the PING; its discard settles it, out of nothing in flight.
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(7U, 7U * kMs), events) == QuicRecoveryError::None);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(8U, 8U * kMs), events) == QuicRecoveryError::None);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(9U, 9U * kMs), events) == QuicRecoveryError::None);
    REQUIRE(events.of('d') == 3U);
    CHECK(events.numbers[0] == 0U);
    CHECK(events.numbers[1] == 1U);
    CHECK(events.numbers[2] == 3U); // 5 keeps its entry, the record of the skipped 4
    CHECK(recovery.bytes_in_flight() == 4U * 1200U);
    // Only 6 is left to give (5 holds the skipped 4): data stops at the reserve, a probe still goes, then nothing.
    CHECK_FALSE(recovery.can_send_data(QuicSpace::Application));
    REQUIRE(recovery.can_send(QuicSpace::Application));
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(10U, 10U * kMs), events) == QuicRecoveryError::None);
    CHECK(events.of('d') == 4U);
    CHECK_FALSE(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.on_sent(QuicSpace::Application, packet(11U, 11U * kMs), events) == QuicRecoveryError::Full);
    // A given-up number was sent: acknowledging it is no error and reports nothing; the skipped one still is.
    const QuicAckOutcome late = recovery.on_ack(QuicSpace::Application, ack_of(0U, 3U).ack(), 20U * kMs, events);
    CHECK(late.error == QuicRecoveryError::None);
    CHECK(late.acked_packets == 1U); // the PING
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(4U, 6U).ack(), 21U * kMs, events).error ==
          QuicRecoveryError::AckOfUnsent);
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(5U, 10U).ack(), 22U * kMs, events).acked_packets == 5U);
}

TEST_CASE("quic recovery: the storage bounds what is in flight; numbers only rise", "[net][quic][recovery]")
{
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicSentEntry application[3];
    QuicRecovery  recovery(QuicRecoveryConfig{QuicSide::Server}, Span<QuicSentEntry>(initial, 1U),
                           Span<QuicSentEntry>(handshake, 1U), Span<QuicSentEntry>(application, 3U));
    Events        events;
    for (u64 n = 0U; n < 3U; ++n)
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(n, n), events) == QuicRecoveryError::None);
    }
    CHECK_FALSE(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.on_sent(QuicSpace::Application, packet(3U, 3U), events) == QuicRecoveryError::Full);
    // Acknowledging the middle packet frees nothing until the oldest settles; the ring then wraps.
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(1U, 1U).ack(), kMs, events).acked_packets == 1U);
    CHECK_FALSE(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(0U, 0U).ack(), kMs, events).acked_packets == 1U);
    CHECK(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.on_sent(QuicSpace::Application, packet(2U, 4U), events) == QuicRecoveryError::BadNumber);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(7U, 4U), events) == QuicRecoveryError::None);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(8U, 5U), events) == QuicRecoveryError::None);
    CHECK(recovery.on_ack(QuicSpace::Application, ack_of(5U, 7U).ack(), kMs, events).error ==
          QuicRecoveryError::AckOfUnsent); // 3 to 6 were skipped
    const QuicAckOutcome late = recovery.on_ack(QuicSpace::Application, ack_of(7U, 8U).ack(), kMs, events);
    CHECK(late.acked_packets == 2U);
    CHECK(late.lost.packets == 1U); // 2, six below the largest acknowledged
    CHECK(recovery.bytes_in_flight() == 0U);
    CHECK(recovery.can_send(QuicSpace::Application));
    CHECK(recovery.on_sent(QuicSpace::Application, packet(crd::crypto::kQuicMaxPacketNumber + 1U, 6U), events) ==
          QuicRecoveryError::BadNumber);
}

TEST_CASE("quic recovery: a skipped number stays unsent once the packets around it settle", "[net][quic][recovery]")
{
    // RFC 9000 section 21.4: the skipped numbers are what an optimistic acknowledgement gives itself away by. A run
    // is the packet's after it, so it stays unsent while that packet is held, below the oldest one too.
    Fixture f(QuicSide::Server);
    f.send(QuicSpace::Application, 0U, 0U);
    f.send(QuicSpace::Application, 2U, kMs); // 1 skipped
    f.send(QuicSpace::Application, 5U, kMs); // 3 and 4 skipped
    REQUIRE(f.ack(QuicSpace::Application, 0U, 0U, 10U * kMs).acked_packets == 1U);
    CHECK(f.ack(QuicSpace::Application, 1U, 1U, 11U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 0U, 2U, 12U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 4U, 4U, 13U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 5U, 6U, 14U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 2U, 2U, 15U * kMs).acked_packets == 1U);
    CHECK(f.ack(QuicSpace::Application, 5U, 5U, 16U * kMs).acked_packets == 1U);
}

TEST_CASE("quic recovery: a range joining two acknowledged stretches across a skipped number is refused",
          "[net][quic][recovery]")
{
    Fixture f(QuicSide::Server);
    for (u64 n = 0U; n < 10U; ++n)
    {
        if (n != 5U)
        {
            f.send(QuicSpace::Application, n, n * kMs);
        }
    }
    // 0 lost and held for a late acknowledgement keeps both stretches stored.
    REQUIRE(f.ack(QuicSpace::Application, 1U, 4U, 20U * kMs).lost.packets == 1U);
    REQUIRE(f.ack(QuicSpace::Application, 6U, 9U, 21U * kMs).acked_packets == 4U);
    CHECK(f.ack(QuicSpace::Application, 1U, 9U, 22U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 3U, 7U, 23U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 4U, 6U, 24U * kMs).error == QuicRecoveryError::AckOfUnsent);
    CHECK(f.ack(QuicSpace::Application, 5U, 5U, 25U * kMs).error == QuicRecoveryError::AckOfUnsent);
    const QuicAckOutcome again = f.ack(QuicSpace::Application, 1U, 4U, 26U * kMs);
    CHECK(again.error == QuicRecoveryError::None);
    CHECK(again.acked_packets == 0U);
    CHECK(f.ack(QuicSpace::Application, 6U, 9U, 27U * kMs).error == QuicRecoveryError::None);
}

TEST_CASE("quic recovery: a held loss between two acknowledged stretches is still found by a late acknowledgement",
          "[net][quic][recovery]")
{
    // The walks jump acknowledged stretches only: a jump never runs past a lost entry, whose jump field holds its
    // loss time.
    Fixture f(QuicSide::Server);
    for (u64 n = 0U; n < 40U; ++n)
    {
        f.send(QuicSpace::Application, n, 0U);
    }
    REQUIRE(f.ack(QuicSpace::Application, 1U, 3U, 10U * kMs).lost.packets == 1U); // 0
    const QuicAckRange first[2] = {{21U, 24U}, {1U, 19U}};
    const AckFrame around(ConstSpan<QuicAckRange>(first, 2U));
    REQUIRE(f.recovery.on_ack(QuicSpace::Application, around.ack(), 11U * kMs, f.events).lost.packets == 1U); // 20
    const QuicAckRange both[2] = {{21U, 39U}, {1U, 19U}};
    const AckFrame rest_frame(ConstSpan<QuicAckRange>(both, 2U));
    const QuicAckOutcome rest = f.recovery.on_ack(QuicSpace::Application, rest_frame.ack(), 12U * kMs, f.events);
    REQUIRE(rest.acked_packets == 15U);
    REQUIRE(rest.lost.packets == 0U);
    const QuicAckOutcome late = f.ack(QuicSpace::Application, 0U, 39U, 13U * kMs);
    CHECK(late.spurious_packets == 2U);
    CHECK(late.acked_packets == 0U);
    CHECK(f.recovery.bytes_in_flight() == 0U);
    CHECK(f.recovery.stored(QuicSpace::Application) == 0U);
}

TEST_CASE("quic recovery: an ACK frame costs what it settles, never the acknowledged entries stored behind a held "
          "loss",
          "[net][quic][recovery]")
{
    // A lost packet waits a probe period for a late acknowledgement at the head (RFC 9002 section 6.1), so every
    // packet acknowledged after it stays stored while each frame names them again (its first range reaches back to
    // the loss). The walks jump that stretch: per frame they look at the entries it settles, the held loss and a
    // few jumps, however many are stored.
    constexpr usize capacity = 8192U;
    static QuicSentEntry application[capacity];
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicRecovery recovery(QuicRecoveryConfig{QuicSide::Server}, Span<QuicSentEntry>(initial, 1U),
                          Span<QuicSentEntry>(handshake, 1U), Span<QuicSentEntry>(application, capacity));
    Events events;
    for (u64 n = 0U; n < capacity; ++n)
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(n, n * 1000U), events) == QuicRecoveryError::None);
    }
    const u64 now = 10U * kMs;
    REQUIRE(recovery.on_ack(QuicSpace::Application, ack_of(1U, 3U).ack(), now, events).lost.packets == 1U);
    const u64 before = recovery.visited();
    usize frames = 0U;
    u64 acked = 0U;
    for (u64 largest = 5U; largest < capacity; largest += 2U)
    {
        const QuicAckOutcome out =
            recovery.on_ack(QuicSpace::Application, ack_of(1U, largest).ack(), now + largest, events);
        REQUIRE(out.error == QuicRecoveryError::None);
        REQUIRE(out.lost.packets == 0U);
        acked += out.acked_packets;
        ++frames;
    }
    CHECK(acked == capacity - 4U);
    CHECK(recovery.stored(QuicSpace::Application) == capacity); // the held loss keeps every one
    CHECK(recovery.visited() - before <= 16U * frames);

    // The late acknowledgement finds the loss below the whole stretch, and the head then gives every entry back.
    const QuicAckOutcome late =
        recovery.on_ack(QuicSpace::Application, ack_of(0U, capacity - 1U).ack(), now + kMs, events);
    CHECK(late.spurious_packets == 1U);
    CHECK(late.acked_packets == 0U);
    CHECK(recovery.bytes_in_flight() == 0U);
    CHECK(recovery.stored(QuicSpace::Application) == 0U);
}

TEST_CASE("quic recovery: a probe timeout over a storage full of unacknowledged packets declares the oldest lost so "
          "its probes can leave",
          "[net][quic][recovery]")
{
    // A path that drops every packet the storage holds (a black hole) leaves nothing to acknowledge them: without
    // room the probes that would find out could never be sent.
    QuicSentEntry initial[1];
    QuicSentEntry handshake[1];
    QuicSentEntry application[5];
    QuicRecoveryConfig config{QuicSide::Server};
    config.reserved_entries = 2U;
    QuicRecovery recovery(config, Span<QuicSentEntry>(initial, 1U), Span<QuicSentEntry>(handshake, 1U),
                          Span<QuicSentEntry>(application, 5U));
    recovery.confirm_handshake(0U);
    Events events;
    for (u64 n = 0U; n < 5U; ++n)
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, packet(n, kMs), events) == QuicRecoveryError::None);
    }
    REQUIRE_FALSE(recovery.can_send(QuicSpace::Application));
    const QuicTimeout timeout = recovery.on_timeout(recovery.loss_timer_ns(), events);
    REQUIRE(timeout.kind == QuicTimeoutKind::Probe);
    CHECK(timeout.probes == 2U);
    // The two oldest give their entries to the two probes.
    CHECK(timeout.lost.packets == 2U);
    CHECK(timeout.lost.bytes == 2400U);
    REQUIRE(events.of('l') == 2U);
    CHECK(events.numbers[0] == 0U);
    CHECK(events.numbers[1] == 1U);
    CHECK(recovery.bytes_in_flight() == 3U * 1200U);
    CHECK(recovery.pto_count() == 1U);
    const u64 now = recovery.loss_timer_ns();
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(5U, now), events) == QuicRecoveryError::None);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(6U, now), events) == QuicRecoveryError::None);
    CHECK_FALSE(recovery.can_send(QuicSpace::Application));
    // Their entries went to the probes, so a late acknowledgement of one finds nothing to report; with room, the
    // next timeout only probes.
    const QuicAckOutcome late = recovery.on_ack(QuicSpace::Application, ack_of(1U, 6U).ack(), now + kMs, events);
    CHECK(late.error == QuicRecoveryError::None);
    CHECK(late.acked_packets == 5U);
    CHECK(late.spurious_packets == 0U);
    REQUIRE(recovery.on_sent(QuicSpace::Application, packet(7U, now + kMs), events) == QuicRecoveryError::None);
    const QuicTimeout again = recovery.on_timeout(recovery.loss_timer_ns(), events);
    CHECK(again.kind == QuicTimeoutKind::Probe);
    CHECK(again.lost.packets == 0U);

    // A client's anti-deadlock probe, its Initial entries held by padded ACK packets nothing acknowledges: in flight,
    // they keep their entries as ACK-only packets would not.
    QuicSentEntry client_initial[2];
    QuicSentEntry client_handshake[1];
    QuicSentEntry client_application[1];
    QuicRecovery client(QuicRecoveryConfig{QuicSide::Client}, Span<QuicSentEntry>(client_initial, 2U),
                        Span<QuicSentEntry>(client_handshake, 1U), Span<QuicSentEntry>(client_application, 1U));
    Events seen;
    REQUIRE(client.on_sent(QuicSpace::Initial, packet(0U, 0U), seen) == QuicRecoveryError::None);
    REQUIRE(client.on_ack(QuicSpace::Initial, ack_of(0U, 0U).ack(), 100U * kMs, seen).acked_packets == 1U);
    for (const u64 n : {1U, 2U})
    {
        QuicSentPacket padded = packet(n, (140U + (10U * n)) * kMs, false);
        padded.in_flight = true;
        REQUIRE(client.on_sent(QuicSpace::Initial, padded, seen) == QuicRecoveryError::None);
    }
    REQUIRE_FALSE(client.can_send(QuicSpace::Initial));
    const QuicTimeout stuck = client.on_timeout(client.loss_timer_ns(), seen);
    CHECK(stuck.kind == QuicTimeoutKind::AntiDeadlock);
    CHECK(stuck.space == QuicSpace::Initial);
    CHECK(stuck.lost.packets == 1U);
    CHECK(stuck.lost.bytes == 1200U);
    CHECK(client.can_send(QuicSpace::Initial));
}

TEST_CASE("quic recovery: the next timer is the earliest of loss detection and every owed ACK",
          "[net][quic][recovery]")
{
    Fixture f(QuicSide::Server);
    CHECK(f.recovery.next_timer_ns() == kNeverNs);
    CHECK(f.recovery.on_received(QuicSpace::Application, 0U, true, Ecn::NotEct, 5U * kMs));
    CHECK(f.recovery.next_timer_ns() == 5U * kMs + kMaxAckDelay);
    CHECK(f.recovery.on_received(QuicSpace::Handshake, 0U, true, Ecn::NotEct, 6U * kMs));
    CHECK(f.recovery.next_timer_ns() == 6U * kMs);
    u8 room[32];
    REQUIRE(f.recovery.write_ack(QuicSpace::Handshake, Span<u8>(room, sizeof(room)), 6U * kMs).bytes != 0U);
    CHECK(f.recovery.next_timer_ns() == 5U * kMs + kMaxAckDelay);
    f.send(QuicSpace::Initial, 0U, 0U);
    CHECK(f.recovery.next_timer_ns() == 5U * kMs + kMaxAckDelay);
}

TEST_CASE("quic recovery: a rejected 0-RTT leaves the Application space's packets without a congestion signal, and "
          "numbers continue",
          "[net][quic][recovery]")
{
    Fixture f;
    f.send(QuicSpace::Initial, 0U, 0U);
    f.send(QuicSpace::Application, 0U, 0U);
    f.send(QuicSpace::Application, 1U, kMs);
    CHECK(f.recovery.bytes_in_flight() == 3U * 1200U);
    f.recovery.reject_early(2U * kMs, f.events);
    CHECK(f.events.of('d') == 2U); // the two 0-RTT packets, as RFC 9002 section 6.4 discards them
    CHECK(f.events.of('l') == 0U);
    CHECK(f.recovery.bytes_in_flight() == 1200U); // the Initial stays in flight
    CHECK(f.recovery.can_send(QuicSpace::Application));
    CHECK(f.recovery.on_sent(QuicSpace::Application, packet(1U, 2U * kMs), f.events) == QuicRecoveryError::BadNumber);
    f.send(QuicSpace::Application, 2U, 2U * kMs);
    CHECK(f.ack(QuicSpace::Initial, 0U, 0U, 3U * kMs).rtt_sampled);
    CHECK(f.events.of('a') == 1U);
}

// ---- Receive timestamps (draft-ietf-quic-receive-ts-04) ----

TEST_CASE("quic recovery: the receive timestamp log reports the latest times of acknowledged packets, latest first",
          "[net][quic][recovery][receive-timestamps]")
{
    const QuicAckRange ranges[] = {{5U, 6U}, {0U, 3U}};
    const ConstSpan<QuicAckRange> acked(ranges, 2U);
    QuicReceiveTimestamp out[kQuicMaxReceiveTimestamps];
    const Span<QuicReceiveTimestamp> room(out, kQuicMaxReceiveTimestamps);
    QuicReceiveTimestampLog log;
    QuicReceiveRecords records;
    CHECK_FALSE(log.enabled());
    log.record(records, 0U, 10U * kMs);
    CHECK(log.take(records, acked, room) == 0U); // not asked for: nothing recorded

    // Packet 2 arrives after 3, packet 6 is processed last with the earliest time (held for its keys): at or below
    // the basis, never reported. Four asked for: the four latest times, latest first.
    log.configure(4U, 0U);
    REQUIRE(log.enabled());
    const u64 arrivals[][2] = {{0U, 10U}, {1U, 11U}, {3U, 12U}, {2U, 13U}, {5U, 14U}, {6U, 9U}};
    for (const auto& arrival : arrivals)
    {
        log.record(records, arrival[0], arrival[1] * kMs);
    }
    REQUIRE(log.take(records, acked, room) == 4U);
    const QuicReceiveTimestamp expected[] = {{5U, 4000U}, {2U, 3000U}, {3U, 2000U}, {1U, 1000U}};
    for (usize index = 0U; index < 4U; ++index)
    {
        CHECK((out[index].number == expected[index].number && out[index].time == expected[index].time));
    }
    CHECK(log.take(records, acked, room) == 0U); // reported once: every record forgotten

    // Units of 2^3 microseconds; a packet the frame does not acknowledge is left out.
    log.configure(4U, 3U);
    log.record(records, 1U, (10U * kMs) + 80000U);
    log.record(records, 9U, 20U * kMs);
    REQUIRE(log.take(records, acked, room) == 1U);
    CHECK((out[0].number == 1U && out[0].time == 10U)); // 80 us past the basis' microsecond, in 8 us units

    // The latest kQuicMaxReceiveTimestamps processed are kept.
    log.configure(kQuicMaxReceiveTimestamps, 0U);
    for (u64 number = 100U; number < 140U; ++number)
    {
        log.record(records, number, number * kMs);
    }
    const QuicAckRange all{100U, 139U};
    REQUIRE(log.take(records, ConstSpan<QuicAckRange>(&all, 1U), room) == kQuicMaxReceiveTimestamps);
    CHECK(out[0].number == 139U);
    CHECK(out[kQuicMaxReceiveTimestamps - 1U].number == 108U);

    // A peer asking for more is held to kQuicMaxReceiveTimestamps; asking for none stops the records and reports.
    log.configure(1000U, 63U);
    log.record(records, 140U, 141U * kMs);
    log.configure(0U, 0U);
    log.record(records, 141U, 142U * kMs);
    CHECK(log.take(records, ConstSpan<QuicAckRange>(&all, 1U), room) == 0U);

    // One basis for every slot (section 6.1): slot 1's first record sets it, and slot 0's packet 5 ms later reads
    // 5 ms past it.
    QuicReceiveTimestampLog paths;
    paths.configure(4U, 0U);
    QuicReceiveRecords first;
    QuicReceiveRecords second;
    paths.record(second, 0U, 10U * kMs);
    paths.record(first, 0U, 15U * kMs);
    REQUIRE(paths.take(first, acked, room) == 1U);
    CHECK((out[0].number == 0U && out[0].time == 5000U));
    REQUIRE(paths.take(second, acked, room) == 1U);
    CHECK((out[0].number == 0U && out[0].time == 0U));
}

TEST_CASE("quic recovery: an ACK_RECEIVE_TIMESTAMPS frame carries receive times to the sender's packets",
          "[net][quic][recovery][receive-timestamps]")
{
    // The receiver: packets 0 to 9 arrive a millisecond apart from 100 ms, 5 after 6; it reports in units of 4 us.
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    QuicReceiveTimestampLog log;
    QuicReceiveRecords records;
    log.configure(kQuicMaxReceiveTimestamps, 2U);
    const u64 order[] = {0U, 1U, 2U, 3U, 4U, 6U, 5U, 7U, 8U, 9U};
    for (usize index = 0U; index < 10U; ++index)
    {
        const u64 at = (100U + index) * kMs;
        REQUIRE(tracker.on_received(order[index], true, Ecn::NotEct, at, kRfcRule));
        log.record(records, order[index], at);
    }
    u8 room[256];
    const QuicAckWrite written = tracker.write(Span<u8>(room, sizeof(room)), 110U * kMs, 3U, &log, &records);
    REQUIRE(written.bytes != 0U);
    WireReader in(ConstSpan<u8>(room, written.bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    REQUIRE(frame.ack.timestamps);
    CHECK(frame.ack.timestamp_count == 10U);
    CHECK(frame.ack.timestamp_range_count == 4U); // 9 to 7, 5, 6, then 4 to 0

    // The sender sent them a millisecond apart from 60 ms: each gets its receive time on the peer's clock, so the
    // differences are the arrival differences exactly.
    Fixture f;
    for (u64 number = 0U; number < 10U; ++number)
    {
        f.send(QuicSpace::Application, number, (60U + number) * kMs);
    }
    QuicPeerReceiveTimes times;
    REQUIRE(times.read(frame.ack, 2U, f.recovery, 111U * kMs) == 10U);
    for (usize index = 0U; index < 10U; ++index)
    {
        CHECK(times.find(order[index]) - times.find(0U) == index * kMs);
    }
    CHECK(times.find(10U) == kNeverNs);
    REQUIRE(f.recovery.on_ack(QuicSpace::Application, frame.ack, 111U * kMs, f.events).error ==
            QuicRecoveryError::None);
    // Acknowledged now: a repeated report times nothing.
    CHECK(times.read(frame.ack, 2U, f.recovery, 112U * kMs) == 0U);
    CHECK(times.find(0U) == kNeverNs);

    // Implausible: two packets sent together received 1 s apart, read 50 ms after their sending, and a time past
    // nanoseconds, each refused whole (refused()); a packet never sent or reported twice times nothing.
    for (u64 number = 10U; number < 14U; ++number)
    {
        f.send(QuicSpace::Application, number, 200U * kMs);
    }
    f.send(QuicSpace::Application, 14U, 240U * kMs);
    const QuicAckRange sent{0U, 14U};
    const auto report = [&](std::initializer_list<QuicReceiveTimestamp> list, u64 exponent)
    {
        const crd::containers::Array<QuicReceiveTimestamp> stamps(list);
        u8 bytes[128];
        const usize size =
            write_quic_ack(ConstSpan<QuicAckRange>(&sent, 1U), 0U, nullptr, Span<u8>(bytes, sizeof(bytes)),
                           ConstSpan<QuicReceiveTimestamp>(stamps.data(), stamps.size()));
        REQUIRE(size != 0U);
        WireReader reader(ConstSpan<u8>(bytes, size));
        QuicFrame read;
        REQUIRE(read_quic_frame(reader, read) == QuicTransportError::NoError);
        return times.read(read.ack, exponent, f.recovery, 250U * kMs);
    };
    CHECK(report({{12U, 1050000U}, {11U, 50000U}}, 0U) == 0U);
    CHECK(times.refused());
    CHECK(times.find(12U) == kNeverNs);
    CHECK(report({{12U, 1040000U}, {11U, 1000000U}, {10U, 1000000U}}, 0U) == 3U);
    CHECK_FALSE(times.refused());
    CHECK(times.find(12U) - times.find(11U) == 40U * kMs);
    CHECK(report({{12U, crd::net::kQuicMaxVarint}}, 20U) == 0U);
    CHECK(times.refused());
    CHECK(report({{12U, 900U}, {12U, 800U}, {9U, 700U}}, 0U) == 1U);
    CHECK_FALSE(times.refused());
    CHECK(times.find(12U) == 900U * 1000U);
    times.clear();
    CHECK_FALSE(times.refused());

    // Section 7.3's bounds, fixed from the draft before any run: 13 sent at 200 ms and 14 at 240 ms, the frame read at
    // 250 ms, so 14 arrived at most 50 ms after 13 (13's sending to now) and at most 10 ms before it (14's sending to
    // now). Allowed beyond each: 1 us (a unit) and 48.828 us (50 ms / 1024). The one-way spread alone, bounded by the
    // 50 ms since 13's sending, let 14 arrive 90 ms after 13.
    CHECK(report({{14U, 1070000U}, {13U, 1000000U}}, 0U) == 0U);
    CHECK(report({{14U, 1050050U}, {13U, 1000000U}}, 0U) == 0U);
    CHECK(times.refused());
    CHECK(report({{14U, 1050049U}, {13U, 1000000U}}, 0U) == 2U);
    CHECK_FALSE(times.refused());
    CHECK(times.find(14U) - times.find(13U) == 50049U * 1000U);
    CHECK(report({{13U, 1010050U}, {14U, 1000000U}}, 0U) == 0U);
    CHECK(report({{13U, 1010049U}, {14U, 1000000U}}, 0U) == 2U);
    // In units of 2^10 us the allowance is one such unit (1.024 ms) and the same 48.828 us: 49 units (50.176 ms) pass,
    // 50 (51.2 ms) do not.
    CHECK(report({{14U, 1000U + 49U}, {13U, 1000U}}, 10U) == 2U);
    CHECK(report({{14U, 1000U + 50U}, {13U, 1000U}}, 10U) == 0U);
}

TEST_CASE("quic recovery: receive timestamps take the room the ranges leave, the oldest given up first",
          "[net][quic][recovery][receive-timestamps]")
{
    QuicAckTracker tracker;
    tracker.reset(QuicSpace::Application);
    QuicReceiveTimestampLog log;
    QuicReceiveRecords records;
    log.configure(kQuicMaxReceiveTimestamps, 0U);
    const auto receive = [&](u64 from, u64 to)
    {
        for (u64 number = from; number < to; ++number)
        {
            REQUIRE(tracker.on_received(number, true, Ecn::NotEct, (1000U + number) * kMs, kRfcRule));
            log.record(records, number, (1000U + number) * kMs);
        }
    };
    receive(0U, 8U);
    const QuicAckRange whole{0U, 7U};
    const usize plain = quic_ack_bytes(ConstSpan<QuicAckRange>(&whole, 1U), 0U);
    // Room for the ranges alone: an ACK frame of type 0x02, and the times forgotten.
    u8 room[256];
    QuicAckWrite written = tracker.write(Span<u8>(room, plain), 1007U * kMs, 3U, &log, &records);
    REQUIRE(written.bytes == plain);
    CHECK(room[0] == 0x02U);
    // Room for three timestamps of eight: the three latest.
    receive(8U, 16U);
    const QuicAckRange next{0U, 15U};
    const QuicReceiveTimestamp three[] = {{15U, 15000U}, {14U, 14000U}, {13U, 13000U}};
    const usize fits =
        quic_ack_bytes(ConstSpan<QuicAckRange>(&next, 1U), 0U, nullptr, ConstSpan<QuicReceiveTimestamp>(three, 3U));
    REQUIRE(fits != 0U);
    written = tracker.write(Span<u8>(room, fits), 1015U * kMs, 3U, &log, &records);
    REQUIRE(written.bytes == fits);
    WireReader in(ConstSpan<u8>(room, written.bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    REQUIRE(frame.ack.timestamp_count == 3U);
    QuicAckTimestamps walk(frame.ack);
    QuicReceiveTimestamp stamp;
    REQUIRE(walk.next(stamp));
    CHECK(stamp.number == 15U);
}

TEST_CASE("quic recovery: a new path starts the estimate again and keeps what the old path sent out of it",
          "[net][quic][recovery][net-path]")
{
    Fixture f;
    f.confirmed_with_rtt(50U * kMs);
    const QuicSpace app = QuicSpace::Application;
    f.send(app, 1U, 60U * kMs);
    f.send(app, 2U, 60U * kMs);
    f.send(app, 3U, 60U * kMs);
    REQUIRE(f.recovery.bytes_in_flight() == 3U * 1200U);
    CHECK(f.recovery.path_floor() == 0U);
    f.recovery.restart_path(70U * kMs);
    CHECK(f.recovery.path_floor() == 4U);
    CHECK(f.recovery.bytes_in_flight() == 0U);
    CHECK_FALSE(f.recovery.rtt().sampled());
    CHECK(f.recovery.rtt().smoothed_ns == kQuicInitialRttNs);
    CHECK(f.recovery.packet_threshold() == kQuicPacketThreshold);
    CHECK(f.recovery.carried_ns() == 0U);
    CHECK(f.recovery.loss_timer_ns() != kNeverNs); // the old packets still have a probe timeout: their frames
    // A packet on the new path counts; one sent off the path (a validation elsewhere) does not.
    f.send(app, 4U, 80U * kMs);
    QuicSentPacket off = packet(5U, 80U * kMs);
    off.off_path = true;
    REQUIRE(f.recovery.on_sent(app, off, f.events) == QuicRecoveryError::None);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK(f.recovery.on_path(app, packet(4U, 0U)));
    CHECK_FALSE(f.recovery.on_path(app, packet(3U, 0U)));
    CHECK_FALSE(f.recovery.on_path(app, off));
    CHECK(f.recovery.on_path(QuicSpace::Handshake, packet(0U, 0U)));
    // The old packets acknowledged alone: settled, no sample, no bytes.
    QuicAckOutcome old = f.ack(app, 1U, 2U, 90U * kMs);
    CHECK(old.acked_packets == 2U);
    CHECK(old.acked_bytes == 0U);
    CHECK_FALSE(old.rtt_sampled);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    // The off-path packet acknowledged as the largest: still no sample of the new path.
    old = f.ack(app, 5U, 5U, 95U * kMs);
    CHECK_FALSE(old.rtt_sampled);
    CHECK(old.acked_bytes == 0U);
    CHECK(f.recovery.carried_ns() == 0U); // neither says the new path carried
    // The new path's packet: its sample and its bytes. Packet 3, outstanding below it, is lost by the threshold
    // later, and its bytes count in no loss.
    const QuicAckOutcome fresh = f.ack(app, 4U, 4U, 100U * kMs);
    CHECK(fresh.rtt_sampled);
    CHECK(fresh.acked_bytes == 1200U);
    CHECK(f.recovery.carried_ns() == 80U * kMs);
    CHECK(f.recovery.rtt().latest_ns == 20U * kMs);
    CHECK(f.recovery.bytes_in_flight() == 0U);
    const QuicTimeout timeout = f.recovery.on_timeout(f.recovery.loss_timer_ns(), f.events);
    CHECK(timeout.lost.bytes == 0U);
    CHECK(f.events.of('l') == 1U);
}

namespace
{
QuicSentPacket sent_on(usize path, u64 number, u64 sent_ns)
{
    QuicSentPacket out = packet(number, sent_ns);
    out.path = static_cast<u8>(path);
    return out;
}

// A Fixture with storage for slots 1 to 3 (and for slot 0 reopened).
struct Paths : Fixture
{
    QuicSentEntry second[16];
    QuicSentEntry third[16];
    QuicSentEntry fourth[16];
    QuicPathRecovery states[kQuicMaxPaths];

    using Fixture::Fixture;
    bool open(usize path)
    {
        QuicSentEntry* const storage[kQuicMaxPaths] = {fourth, second, third, fourth};
        return recovery.open_path(path, states[path], Span<QuicSentEntry>(storage[path], 16U));
    }
    void send_on(usize path, u64 number, u64 sent_ns)
    {
        REQUIRE(recovery.on_sent(QuicSpace::Application, sent_on(path, number, sent_ns), events) ==
                QuicRecoveryError::None);
    }
    QuicAckOutcome ack_on(usize path, u64 smallest, u64 largest, u64 now_ns, usize via)
    {
        const AckFrame frame = ack_of(smallest, largest);
        return recovery.on_ack(QuicSpace::Application, frame.ack(), now_ns, events, path, via);
    }
};

// The ACK frame `out` holds.
QuicAck read_ack(const u8* out, usize bytes)
{
    WireReader in(ConstSpan<u8>(out, bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    return frame.ack;
}
} // namespace

TEST_CASE("quic recovery: path slots open with storage of their own, and a slot not open is refused and reads empty",
          "[net][quic][recovery][multipath]")
{
    Paths f;
    const QuicSpace app = QuicSpace::Application;
    CHECK(f.recovery.path_open(0U));
    CHECK_FALSE(f.open(0U)); // open from construction
    CHECK_FALSE(f.recovery.open_path(kQuicMaxPaths, f.states[1], Span<QuicSentEntry>(f.second, 16U)));
    CHECK_FALSE(f.recovery.open_path(1U, f.states[1], Span<QuicSentEntry>()));
    CHECK_FALSE(f.recovery.path_open(1U));
    REQUIRE(f.open(1U));
    CHECK_FALSE(f.open(1U));
    // A state an open slot holds is lent to no other.
    CHECK_FALSE(f.recovery.open_path(2U, f.states[1], Span<QuicSentEntry>(f.third, 16U)));
    CHECK(f.recovery.path_open(1U));
    CHECK_FALSE(f.recovery.path_open(2U));
    CHECK_FALSE(f.recovery.path_open(kQuicMaxPaths));

    // Slot 2 is not open; the Initial and Handshake spaces are slot 0's alone.
    CHECK(f.recovery.on_sent(app, sent_on(2U, 0U, 0U), f.events) == QuicRecoveryError::NoPath);
    CHECK(f.recovery.on_sent(QuicSpace::Initial, sent_on(1U, 0U, 0U), f.events) == QuicRecoveryError::NoPath);
    CHECK(f.recovery.on_sent(app, sent_on(kQuicMaxPaths, 0U, 0U), f.events) == QuicRecoveryError::NoPath);
    CHECK_FALSE(f.recovery.can_send(app, 2U));
    CHECK_FALSE(f.recovery.can_send_data(app, 2U));
    CHECK_FALSE(f.recovery.can_send(QuicSpace::Handshake, 1U));
    CHECK(f.recovery.can_send(app, 1U));
    CHECK_FALSE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 0U, 2U));
    CHECK_FALSE(f.recovery.on_received(QuicSpace::Initial, 0U, true, Ecn::NotEct, 0U, 1U));
    u8 out[64];
    CHECK(f.recovery.write_ack(app, Span<u8>(out, sizeof(out)), 0U, 2U).bytes == 0U);
    f.send_on(1U, 0U, 0U);
    const AckFrame frame = ack_of(0U, 0U);
    CHECK(f.recovery.on_ack(app, frame.ack(), kMs, f.events, 2U).error == QuicRecoveryError::NoPath);
    CHECK(f.recovery.on_ack(QuicSpace::Initial, frame.ack(), kMs, f.events, 1U).error == QuicRecoveryError::NoPath);
    // Through a slot not open: nothing changes.
    CHECK(f.recovery.on_ack(app, frame.ack(), kMs, f.events, 1U, 2U).error == QuicRecoveryError::NoPath);
    CHECK(f.recovery.bytes_in_flight(1U) == 1200U);
    CHECK(f.events.count == 0U);
    CHECK(f.recovery.largest_acked(app, 1U) == kQuicNoPacket);

    // Read empty: a closed slot and one out of range, and the Initial space asked for another slot.
    REQUIRE(f.recovery.on_received(QuicSpace::Initial, 0U, true, Ecn::NotEct, 0U));
    for (const usize path : {usize{2U}, kQuicMaxPaths})
    {
        CHECK_FALSE(f.recovery.rtt(path).sampled());
        CHECK(f.recovery.rtt(path).smoothed_ns == kQuicInitialRttNs);
        CHECK(f.recovery.bytes_in_flight(path) == 0U);
        CHECK(f.recovery.pto_count(path) == 0U);
        CHECK(f.recovery.largest_acked(app, path) == kQuicNoPacket);
        CHECK(f.recovery.received(app, path).ranges().empty());
        CHECK(f.recovery.ack_deadline_ns(app, path) == kNeverNs);
        CHECK(f.recovery.unacknowledged_sent_ns(app, 0U, path) == kNeverNs);
    }
    CHECK(f.recovery.received(QuicSpace::Initial, 1U).ranges().empty());
    CHECK_FALSE(f.recovery.received(QuicSpace::Initial).ranges().empty());
}

TEST_CASE("quic recovery: each path numbers, measures and counts its own packets", "[net][quic][recovery][multipath]")
{
    Paths f;
    f.confirmed_with_rtt(50U * kMs);
    const QuicSpace app = QuicSpace::Application;
    REQUIRE(f.open(1U));
    f.send(app, 1U, 60U * kMs);
    f.send_on(1U, 0U, 60U * kMs);
    f.send_on(1U, 1U, 60U * kMs);
    f.send_on(1U, 2U, 60U * kMs);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK(f.recovery.bytes_in_flight(1U) == 3U * 1200U);
    // Numbers rise within the path's own space; slot 0's are its own.
    CHECK(f.recovery.on_sent(app, sent_on(1U, 2U, 61U * kMs), f.events) == QuicRecoveryError::BadNumber);
    CHECK(f.recovery.unacknowledged_sent_ns(app, 2U, 1U) == 60U * kMs);
    CHECK(f.recovery.unacknowledged_sent_ns(app, 2U) == kNeverNs);
    CHECK_FALSE(f.recovery.rtt(1U).sampled());

    const QuicAckOutcome out = f.ack_on(1U, 0U, 2U, 260U * kMs, 1U);
    CHECK(out.acked_packets == 3U);
    CHECK(out.acked_bytes == 3U * 1200U);
    CHECK(out.rtt_sampled);
    CHECK(f.recovery.rtt(1U).latest_ns == 200U * kMs);
    CHECK(f.recovery.rtt().latest_ns == 50U * kMs);
    CHECK(f.recovery.bytes_in_flight(1U) == 0U);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK(f.recovery.largest_acked(app, 1U) == 2U);
    CHECK(f.recovery.largest_acked(app) == 0U);
    REQUIRE(f.events.count == 4U); // packet 0 of slot 0, then the three of slot 1
    for (usize i = 1U; i < 4U; ++i)
    {
        CHECK(f.events.kinds[i] == 'a');
        CHECK(f.events.paths[i] == 1U);
    }
    // Slot 0's acknowledgement of number 1 settles its own packet 1, not slot 1's.
    CHECK(f.ack(app, 1U, 1U, 300U * kMs).acked_packets == 1U);
    CHECK(f.events.paths[4] == 0U);
    CHECK(f.recovery.bytes_in_flight() == 0U);
}

TEST_CASE("quic recovery: loss detection and the reordering thresholds are each path's own",
          "[net][quic][recovery][multipath]")
{
    Paths f;
    f.confirmed_with_rtt(10U * kMs);
    const QuicSpace app = QuicSpace::Application;
    REQUIRE(f.open(1U));
    f.send_on(1U, 0U, 20U * kMs);
    REQUIRE(f.ack_on(1U, 0U, 0U, 320U * kMs, 1U).rtt_sampled); // a 300 ms path beside a 10 ms one
    for (u64 number = 1U; number <= 5U; ++number)
    {
        f.send_on(1U, number, 400U * kMs);
    }
    // Packets 1 and 2 by the packet threshold; 3 and 4 wait for slot 1's 9/8 of 300 ms (slot 0's would have taken
    // them, 300 ms after their sending, at once).
    const QuicAckOutcome out = f.ack_on(1U, 5U, 5U, 700U * kMs, 1U);
    CHECK(out.lost.packets == 2U);
    CHECK(f.recovery.loss_delay_ns(1U) == 337500U * 1000U);
    CHECK(f.recovery.loss_delay_ns() < 20U * kMs);
    CHECK(f.recovery.loss_timer_ns() == 400U * kMs + f.recovery.loss_delay_ns(1U));
    const QuicTimeout timeout = f.recovery.on_timeout(f.recovery.loss_timer_ns(), f.events);
    CHECK(timeout.kind == QuicTimeoutKind::Loss);
    CHECK(timeout.space == app);
    CHECK(timeout.path == 1U);
    CHECK(timeout.lost.packets == 2U);
    CHECK(f.events.of('l') == 4U);
    // Packet 1 arrives late: slot 1's packet threshold rises to the reordering seen, slot 0's stays.
    const QuicAckOutcome late = f.ack_on(1U, 1U, 1U, 740U * kMs, 1U);
    CHECK(late.spurious_packets == 1U);
    CHECK(f.recovery.packet_threshold(1U) == 5U);
    CHECK(f.recovery.packet_threshold() == kQuicPacketThreshold);
    CHECK(f.recovery.reorder_steps() == 0U);
}

TEST_CASE("quic recovery: one timer serves every path's probe timeout, and a probe backs off its own path alone",
          "[net][quic][recovery][multipath]")
{
    Paths f;
    const QuicSpace app = QuicSpace::Application;
    REQUIRE(f.open(1U));
    // Before confirmation, no Application space's timeout arms (RFC 9002 section 6.2.1).
    f.send_on(1U, 0U, 0U);
    CHECK(f.recovery.loss_timer_ns() == kNeverNs);
    f.recovery.confirm_handshake(0U);
    CHECK(f.recovery.loss_timer_ns() == f.recovery.probe_period_ns(app, 1U));
    REQUIRE(f.ack_on(1U, 0U, 0U, 100U * kMs, 1U).rtt_sampled);
    f.send(app, 0U, 100U * kMs);
    REQUIRE(f.ack(app, 0U, 0U, 110U * kMs).rtt_sampled);
    CHECK(f.recovery.probe_period_ns(app, 1U) > f.recovery.probe_period_ns(app, 0U));

    constexpr u64 sent = 200U * kMs;
    f.send(app, 1U, sent);
    f.send_on(1U, 1U, sent);
    // Slot 0's shorter period fires until its backoff passes slot 1's period.
    usize first_path_probes = 0U;
    for (;;)
    {
        const u64 zero = sent + f.recovery.probe_period_ns(app, 0U);
        const u64 one = sent + f.recovery.probe_period_ns(app, 1U);
        REQUIRE(f.recovery.loss_timer_ns() == ((zero < one) ? zero : one));
        const u32 before_zero = f.recovery.pto_count(0U);
        const u32 before_one = f.recovery.pto_count(1U);
        const QuicTimeout timeout = f.recovery.on_timeout(f.recovery.loss_timer_ns(), f.events);
        REQUIRE(timeout.kind == QuicTimeoutKind::Probe);
        CHECK(timeout.space == app);
        if (timeout.path == 1U)
        {
            CHECK(f.recovery.pto_count(1U) == before_one + 1U);
            CHECK(f.recovery.pto_count(0U) == before_zero);
            break;
        }
        CHECK(timeout.path == 0U);
        CHECK(f.recovery.pto_count(0U) == before_zero + 1U);
        CHECK(f.recovery.pto_count(1U) == before_one);
        ++first_path_probes;
    }
    CHECK(first_path_probes == 3U); // slot 0's 55 ms period doubled three times passes slot 1's 325 ms
    // An acknowledgement resets its own path's backoff.
    REQUIRE(f.ack_on(1U, 1U, 1U, 900U * kMs, 1U).acked_packets == 1U);
    CHECK(f.recovery.pto_count(1U) == 0U);
    CHECK(f.recovery.pto_count(0U) == 3U);
}

TEST_CASE("quic recovery: a path's minimum RTT starts again when its acknowledgements come through another path",
          "[net][quic][recovery][multipath]")
{
    Paths f;
    REQUIRE(f.open(1U));
    const auto exchange = [&f](u64 number, u64 sent_ns, u64 acked_ns, usize via)
    {
        f.send_on(1U, number, sent_ns);
        REQUIRE(f.ack_on(1U, number, number, acked_ns, via).rtt_sampled);
        return f.recovery.rtt(1U).min_ns;
    };
    CHECK(exchange(0U, 0U, 100U * kMs, 1U) == 100U * kMs);
    CHECK(exchange(1U, 100U * kMs, 300U * kMs, 1U) == 100U * kMs);
    // RFC 10069 section 5.4: acknowledgements through slot 0 now, so the minimum restarts from their samples.
    CHECK(exchange(2U, 300U * kMs, 450U * kMs, 0U) == 150U * kMs);
    CHECK(exchange(3U, 450U * kMs, 700U * kMs, 0U) == 150U * kMs);
    CHECK(exchange(4U, 700U * kMs, 820U * kMs, 0U) == 120U * kMs);
    // Through slot 2, which then closes: its next path ID's acknowledgements start the minimum again too.
    REQUIRE(f.open(2U));
    CHECK(exchange(5U, 820U * kMs, 1000U * kMs, 2U) == 180U * kMs);
    REQUIRE(f.recovery.close_path(2U, 1000U * kMs, f.events));
    REQUIRE(f.open(2U));
    CHECK(exchange(6U, 1000U * kMs, 1250U * kMs, 2U) == 250U * kMs);
    CHECK_FALSE(f.recovery.rtt().sampled());
}

TEST_CASE("quic recovery: renew_rtt starts a stale estimate again from the first sample of a packet sent after it, "
          "and a later rise is learned as RFC 9002 section 5.3 learns it",
          "[net][quic][recovery][multipath]")
{
    // The multipath dark case's numbers (2026-12-05): over a 40 ms path, the acknowledgement of a packet sent just
    // before the path went dark came back 3,313 ms later with a reported ACK delay of 3,254 ms. Confirmed, the delay is
    // capped at max_ack_delay, so the held acknowledgements count as path delay: 446 ms smoothed.
    const QuicSpace app = QuicSpace::Application;
    Fixture f;
    f.recovery.set_peer_parameters(kMaxAckDelay, 0U, 0U); // the delay in microseconds
    f.confirmed_with_rtt(40U * kMs);
    f.send(app, 1U, 100U * kMs);
    const QuicAckOutcome late = f.ack(app, 1U, 1U, 3413U * kMs, 3254000U);
    REQUIRE(late.rtt_sampled);
    CHECK(late.rtt_held); // past max_ack_delay: what the connection reads as a path back from the dark
    const u64 held = (7U * 40U * kMs + 3288U * kMs) / 8U;
    CHECK(f.recovery.rtt().smoothed_ns == held);

    // Renewed: nothing changes until a sample comes, and packet 2, sent before, is an average's step still.
    f.send(app, 2U, 3413U * kMs);
    const QuicRtt before = f.recovery.rtt();
    f.recovery.renew_rtt(0U);
    CHECK(f.recovery.rtt().smoothed_ns == before.smoothed_ns);
    CHECK(f.recovery.rtt().variance_ns == before.variance_ns);
    REQUIRE(f.ack(app, 2U, 2U, 3453U * kMs).rtt_sampled);
    CHECK(f.recovery.rtt().smoothed_ns == (7U * held + 40U * kMs) / 8U);

    // Packet 3, sent after: its sample is the estimate, the ACK delay taken off against the kept minimum.
    f.send(app, 3U, 3460U * kMs);
    const QuicAckOutcome prompt = f.ack(app, 3U, 3U, 3505U * kMs, 5000U);
    REQUIRE(prompt.rtt_sampled);
    CHECK_FALSE(prompt.rtt_held);
    CHECK(f.recovery.rtt().smoothed_ns == 40U * kMs);
    CHECK(f.recovery.rtt().variance_ns == 20U * kMs);
    CHECK(f.recovery.rtt().min_ns == 40U * kMs);

    // Once: a real rise after it (the peer reports no delay) moves the average as any sample does.
    f.send(app, 4U, 3510U * kMs);
    REQUIRE(f.ack(app, 4U, 4U, 3610U * kMs).rtt_sampled);
    CHECK(f.recovery.rtt().smoothed_ns == (7U * 40U * kMs + 100U * kMs) / 8U);

    // A slot not open is ignored.
    f.recovery.renew_rtt(1U);
    f.recovery.renew_rtt(kQuicMaxPaths);
    CHECK_FALSE(f.recovery.rtt(1U).sampled());
    CHECK(f.recovery.rtt().smoothed_ns == (7U * 40U * kMs + 100U * kMs) / 8U);
}

TEST_CASE("quic recovery: a closed path's outstanding packets are lost outside every estimate, and its slot is free",
          "[net][quic][recovery][multipath][receive-timestamps]")
{
    Paths f(QuicSide::Server);
    const QuicSpace app = QuicSpace::Application;
    f.recovery.confirm_handshake(0U);
    f.recovery.set_receive_timestamps(4U, 0U);
    REQUIRE(f.open(1U));
    f.events.watch = &f.recovery;
    for (u64 number = 0U; number < 3U; ++number)
    {
        f.send_on(1U, number, 10U * kMs);
    }
    f.send(app, 0U, 10U * kMs);
    REQUIRE(f.ack_on(1U, 0U, 0U, 50U * kMs, 1U).acked_packets == 1U);
    CHECK(f.events.on_path == 1U);
    CHECK(f.recovery.bytes_in_flight(1U) == 2U * 1200U);

    CHECK_FALSE(f.recovery.close_path(3U, 60U * kMs, f.events));
    CHECK_FALSE(f.recovery.close_path(kQuicMaxPaths, 60U * kMs, f.events));
    REQUIRE(f.recovery.close_path(1U, 60U * kMs, f.events));
    REQUIRE(f.events.count == 3U);
    for (usize i = 1U; i < 3U; ++i)
    {
        CHECK(f.events.kinds[i] == 'l');
        CHECK(f.events.numbers[i] == i);
        CHECK(f.events.paths[i] == 1U);
    }
    CHECK(f.events.on_path == 1U); // the slot closed before its packets were reported
    CHECK_FALSE(f.recovery.path_open(1U));
    CHECK_FALSE(f.recovery.on_path(app, sent_on(1U, 1U, 0U)));
    CHECK(f.recovery.bytes_in_flight(1U) == 0U);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK_FALSE(f.recovery.can_send(app, 1U));
    CHECK_FALSE(f.recovery.rtt(1U).sampled());
    CHECK(f.recovery.largest_acked(app, 1U) == kQuicNoPacket);
    CHECK(f.recovery.loss_timer_ns() == 10U * kMs + f.recovery.probe_period_ns(app, 0U));
    // The slot takes the next path ID, numbered from 0 again.
    REQUIRE(f.open(1U));
    f.send_on(1U, 0U, 70U * kMs);
    CHECK(f.recovery.bytes_in_flight(1U) == 1200U);

    // Each slot reports its own packets' receive times on the connection's one basis (draft-ietf-quic-receive-ts-04
    // sections 5 and 6.1): the first record, slot 0's at 80 ms, sets it, and slot 1's PATH_ACK times its packet 0 at
    // 82 ms 2 ms past it.
    REQUIRE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 80U * kMs));
    REQUIRE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 82U * kMs, 1U));
    const auto stamps_of = [](const QuicAck& ack, std::initializer_list<QuicReceiveTimestamp> expected)
    {
        REQUIRE(ack.timestamps);
        CHECK(ack.timestamp_count == expected.size());
        QuicAckTimestamps walk(ack);
        QuicReceiveTimestamp stamp;
        for (const QuicReceiveTimestamp& one : expected)
        {
            REQUIRE(walk.next(stamp));
            CHECK((stamp.number == one.number && stamp.time == one.time));
        }
        CHECK_FALSE(walk.next(stamp));
    };
    u8 out[64];
    QuicAckWrite written = f.recovery.write_ack(app, Span<u8>(out, sizeof(out)), 82U * kMs, 1U, 1U);
    REQUIRE(written.bytes != 0U);
    CHECK((out[0] == 0x83U && out[3] == 0x09U)); // PATH_ACK_RECEIVE_TIMESTAMPS, a 4-byte frame type
    stamps_of(read_ack(out, written.bytes), {{0U, 2000U}});
    written = f.recovery.write_ack(app, Span<u8>(out, sizeof(out)), 82U * kMs);
    REQUIRE(written.bytes != 0U);
    stamps_of(read_ack(out, written.bytes), {{0U, 0U}});
    // Slot 0 closes only once the handshake's spaces are gone; what it recorded and never reported (its packet 1) is
    // forgotten, so the slot reopened for a later path ID on the same state (first_path(), as a connection reclaims
    // it) reports its own packets alone.
    REQUIRE(f.recovery.on_received(app, 1U, true, Ecn::NotEct, 85U * kMs));
    CHECK_FALSE(f.recovery.close_path(0U, 90U * kMs, f.events));
    REQUIRE(f.recovery.discard(QuicSpace::Initial, 90U * kMs, f.events));
    CHECK_FALSE(f.recovery.close_path(0U, 90U * kMs, f.events));
    REQUIRE(f.recovery.discard(QuicSpace::Handshake, 90U * kMs, f.events));
    REQUIRE(f.recovery.close_path(0U, 90U * kMs, f.events));
    CHECK_FALSE(f.recovery.close_path(1U, 90U * kMs, f.events)); // the last open
    REQUIRE(f.recovery.open_path(0U, f.recovery.first_path(), Span<QuicSentEntry>(f.fourth, 16U)));
    REQUIRE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 95U * kMs));
    REQUIRE(f.recovery.on_received(app, 1U, true, Ecn::NotEct, 96U * kMs));
    written = f.recovery.write_ack(app, Span<u8>(out, sizeof(out)), 96U * kMs, 0U, 5U);
    REQUIRE(written.bytes != 0U);
    stamps_of(read_ack(out, written.bytes), {{1U, 16000U}, {0U, 15000U}});
}

TEST_CASE("quic recovery: a PATH_ACK_RECEIVE_TIMESTAMPS report times its own slot's packets alone",
          "[net][quic][recovery][multipath][receive-timestamps]")
{
    // Slot 1 sent 0 to 2 at 10 ms and slot 0 sent 0 and 1 at 30 ms: the same numbers in two path IDs' spaces. A
    // report of slot 1's frame reads slot 1's send times; read for slot 0 it finds only 0 and 1 and their one-way
    // delays spread wider than they could (section 9), so it gives none.
    Paths f;
    f.recovery.confirm_handshake(0U);
    REQUIRE(f.open(1U));
    for (u64 number = 0U; number < 3U; ++number)
    {
        f.send_on(1U, number, 10U * kMs);
    }
    f.send(QuicSpace::Application, 0U, 30U * kMs);
    f.send(QuicSpace::Application, 1U, 30U * kMs);
    const QuicAckRange range{0U, 2U};
    const QuicReceiveTimestamp stamps[] = {{2U, 22000U}, {1U, 21000U}, {0U, 1000U}};
    u8 bytes[64];
    const usize size = write_quic_path_ack(1U, ConstSpan<QuicAckRange>(&range, 1U), 0U, nullptr,
                                           Span<u8>(bytes, sizeof(bytes)), ConstSpan<QuicReceiveTimestamp>(stamps, 3U));
    REQUIRE(size != 0U);
    const QuicAck ack = read_ack(bytes, size);
    QuicPeerReceiveTimes times;
    REQUIRE(times.read(ack, 0U, f.recovery, 40U * kMs, 1U) == 3U);
    CHECK(times.find(2U, 1U) == 22U * kMs);
    CHECK(times.find(0U, 1U) == 1U * kMs);
    CHECK(times.find(2U, 0U) == kNeverNs); // slot 0's number 2 is another packet
    CHECK(times.read(ack, 0U, f.recovery, 40U * kMs, 0U) == 0U);
    CHECK(times.find(0U, 0U) == kNeverNs);
    CHECK(times.read(ack, 0U, f.recovery, 40U * kMs, 2U) == 0U); // a slot not open sent nothing
}

TEST_CASE("quic recovery: a stopped path sends nothing more and still records; slot 0 stops only once the "
          "handshake's spaces are gone, and the last path sending never stops",
          "[net][quic][recovery][multipath]")
{
    // RFC 10069 section 3.4: an abandoned path's packets in flight go back to the queues at once, its received ones
    // are still acknowledged on another path (section 3.4.3), and path ID 0 is abandoned as any other.
    Paths f(QuicSide::Server);
    const QuicSpace app = QuicSpace::Application;
    f.recovery.confirm_handshake(0U);
    REQUIRE(f.open(1U));
    f.events.watch = &f.recovery;
    f.send(app, 0U, 10U * kMs);
    f.send_on(1U, 0U, 10U * kMs);
    CHECK_FALSE(f.recovery.stop_path(0U, 20U * kMs, f.events)); // the Initial and Handshake spaces stand
    CHECK_FALSE(f.recovery.stop_path(2U, 20U * kMs, f.events));
    CHECK_FALSE(f.recovery.stop_path(kQuicMaxPaths, 20U * kMs, f.events));
    REQUIRE(f.recovery.discard(QuicSpace::Initial, 20U * kMs, f.events));
    REQUIRE(f.recovery.discard(QuicSpace::Handshake, 20U * kMs, f.events));
    const usize before = f.events.count;
    REQUIRE(f.recovery.stop_path(0U, 30U * kMs, f.events));
    REQUIRE(f.events.count == before + 1U);
    CHECK(f.events.kinds[before] == 'l');
    CHECK(f.events.numbers[before] == 0U);
    CHECK(f.events.paths[before] == 0U);
    CHECK(f.recovery.path_open(0U));
    CHECK_FALSE(f.recovery.path_sending(0U));
    CHECK_FALSE(f.recovery.can_send(app, 0U));
    CHECK(f.recovery.bytes_in_flight(0U) == 0U);
    CHECK_FALSE(f.recovery.stop_path(0U, 30U * kMs, f.events)); // stopped already
    CHECK_FALSE(f.recovery.stop_path(1U, 30U * kMs, f.events)); // the last path sending
    CHECK(f.recovery.path_sending(1U));
    CHECK(f.recovery.bytes_in_flight(1U) == 1200U);
    CHECK(f.events.count == before + 1U);
    // Still recorded, its acknowledgement owed for another path's packet.
    REQUIRE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 40U * kMs, 0U));
    CHECK(f.recovery.ack_deadline_ns(app, 0U) != kNeverNs);
}

TEST_CASE("quic recovery: every open path's owed ACK is a timer, and an ACK carried on another path retires its ranges",
          "[net][quic][recovery][multipath][receive-timestamps]")
{
    Paths f;
    const QuicSpace app = QuicSpace::Application;
    f.recovery.set_receive_timestamps(4U, 0U);
    REQUIRE(f.open(1U));
    REQUIRE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 10U * kMs, 1U));
    CHECK_FALSE(f.recovery.on_received(app, 0U, true, Ecn::NotEct, 11U * kMs, 1U));
    CHECK(f.recovery.ack_deadline_ns(app, 1U) == 10U * kMs + kMaxAckDelay);
    CHECK(f.recovery.ack_deadline_ns(app) == kNeverNs);
    CHECK(f.recovery.next_timer_ns() == 10U * kMs + kMaxAckDelay);
    for (u64 number = 1U; number < 6U; ++number)
    {
        REQUIRE(f.recovery.on_received(app, number, true, Ecn::NotEct, 12U * kMs, 1U));
    }
    CHECK(f.recovery.next_timer_ns() == 12U * kMs);
    CHECK(f.recovery.received(app).ranges().empty());

    // Slot 1's ranges with its own receive timestamps, the four asked for: 5 to 2, 2 ms past the basis (its packet
    // 0's arrival less a nanosecond), latest first.
    u8 out[64];
    const QuicAckWrite written = f.recovery.write_ack(app, Span<u8>(out, sizeof(out)), 20U * kMs, 1U);
    REQUIRE(written.bytes != 0U);
    CHECK(written.largest == 5U);
    const QuicAck ack = read_ack(out, written.bytes);
    REQUIRE(ack.timestamps);
    CHECK((ack.timestamp_count == 4U && ack.timestamp_range_count == 1U));
    QuicAckTimestamps walk(ack);
    QuicReceiveTimestamp stamp;
    for (u64 number = 5U; number >= 2U; --number)
    {
        REQUIRE(walk.next(stamp));
        CHECK((stamp.number == number && stamp.time == 2000U));
    }
    CHECK(ack.largest == 5U);
    CHECK(f.recovery.ack_deadline_ns(app, 1U) == kNeverNs);
    f.recovery.on_ack_acknowledged(1U, 3U);
    CHECK(same_ranges(f.recovery.received(app, 1U).ranges(), {{4U, 5U}}));
    f.recovery.on_ack_acknowledged(2U, 3U); // not open: nothing
    f.recovery.on_ack_acknowledged(kQuicMaxPaths, 3U);
    CHECK(same_ranges(f.recovery.received(app, 1U).ranges(), {{4U, 5U}}));
}

TEST_CASE("quic recovery: key updates and closing wait on the largest probe period among the open paths, and a path's "
          "new 4-tuple restarts its estimate alone",
          "[net][quic][recovery][multipath]")
{
    Paths f;
    f.confirmed_with_rtt(10U * kMs);
    const QuicSpace app = QuicSpace::Application;
    CHECK(f.recovery.largest_probe_period_ns() == f.recovery.probe_period_ns(app));
    REQUIRE(f.open(1U));
    f.send_on(1U, 0U, 20U * kMs);
    REQUIRE(f.ack_on(1U, 0U, 0U, 320U * kMs, 1U).rtt_sampled);
    CHECK(f.recovery.probe_period_ns(app, 1U) > f.recovery.probe_period_ns(app));
    CHECK(f.recovery.largest_probe_period_ns() == f.recovery.probe_period_ns(app, 1U));

    f.send_on(1U, 1U, 330U * kMs);
    f.send(app, 1U, 330U * kMs);
    f.recovery.restart_path(340U * kMs, 1U);
    CHECK(f.recovery.path_floor(1U) == 2U);
    CHECK(f.recovery.path_floor() == 0U);
    CHECK(f.recovery.bytes_in_flight(1U) == 0U);
    CHECK(f.recovery.bytes_in_flight() == 1200U);
    CHECK_FALSE(f.recovery.rtt(1U).sampled());
    CHECK(f.recovery.rtt().latest_ns == 10U * kMs);
    CHECK_FALSE(f.recovery.on_path(app, sent_on(1U, 1U, 0U)));
    CHECK(f.recovery.on_path(app, sent_on(1U, 2U, 0U)));
    f.recovery.restart_path(340U * kMs, 3U); // not open: nothing
    CHECK(f.recovery.path_floor(3U) == 0U);

    REQUIRE(f.recovery.close_path(1U, 350U * kMs, f.events));
    CHECK(f.recovery.largest_probe_period_ns() == f.recovery.probe_period_ns(app));
}

TEST_CASE("quic recovery: a space's entries move to another storage in order, every answer kept",
          "[net][quic][recovery]")
{
    QuicSentEntry initial[2];
    QuicSentEntry handshake[2];
    QuicSentEntry application[8];
    QuicRecovery recovery(QuicRecoveryConfig{QuicSide::Server}, Span<QuicSentEntry>(initial, 2U),
                          Span<QuicSentEntry>(handshake, 2U), Span<QuicSentEntry>(application, 8U));
    Events events;
    const QuicSpace app = QuicSpace::Application;
    for (u64 number = 0U; number < 8U; ++number)
    {
        REQUIRE(recovery.on_sent(app, packet(number, number * kMs), events) == QuicRecoveryError::None);
    }
    const AckFrame first = ack_of(0U, 3U);
    REQUIRE(recovery.on_ack(app, first.ack(), 20U * kMs, events).error == QuicRecoveryError::None);
    for (u64 number = 8U; number < 12U; ++number) // the ring wraps: 4 to 7, then 8 to 11 in the first slots
    {
        REQUIRE(recovery.on_sent(app, packet(number, 20U * kMs + number), events) == QuicRecoveryError::None);
    }
    CHECK(recovery.stored(app) == 8U);
    CHECK(recovery.storage_size(app) == 8U);
    CHECK_FALSE(recovery.can_send(app));
    const u64 in_flight = recovery.bytes_in_flight();
    // Smaller than what it holds, empty for a space not discarded, or a slot not open: nothing moves.
    QuicSentEntry small[4];
    Span<QuicSentEntry> storage(small, 4U);
    CHECK_FALSE(recovery.swap_storage(app, storage));
    storage = Span<QuicSentEntry>();
    CHECK_FALSE(recovery.swap_storage(app, storage));
    QuicSentEntry larger[16];
    storage = Span<QuicSentEntry>(larger, 16U);
    CHECK_FALSE(recovery.swap_storage(app, storage, 2U));
    CHECK(recovery.storage_size(app, 2U) == 0U);
    CHECK(recovery.stored(app) == 8U);
    // Moved, oldest first: the old storage is the caller's again and every packet answers as it did.
    REQUIRE(recovery.swap_storage(app, storage));
    CHECK(storage.data() == application);
    CHECK(storage.size() == 8U);
    CHECK(recovery.storage_size(app) == 16U);
    CHECK(recovery.stored(app) == 8U);
    CHECK(recovery.can_send(app));
    CHECK(recovery.bytes_in_flight() == in_flight);
    CHECK(recovery.unacknowledged_sent_ns(app, 4U) == 4U * kMs);
    CHECK(recovery.unacknowledged_sent_ns(app, 11U) == 20U * kMs + 11U);
    CHECK(recovery.unacknowledged_sent_ns(app, 3U) == kNeverNs);
    const usize before = events.count;
    const AckFrame second = ack_of(4U, 11U);
    REQUIRE(recovery.on_ack(app, second.ack(), 40U * kMs, events).error == QuicRecoveryError::None);
    REQUIRE(events.count == before + 8U);
    for (usize at = 0U; at < 8U; ++at)
    {
        CHECK(events.kinds[before + at] == 'a');
        CHECK(events.numbers[before + at] == 4U + at);
    }
    CHECK(recovery.bytes_in_flight() == 0U);
    // A space with an acknowledgement of a number it never sent still refuses it after the move.
    const AckFrame unsent = ack_of(12U, 12U);
    CHECK(recovery.on_ack(app, unsent.ack(), 41U * kMs, events).error == QuicRecoveryError::AckOfUnsent);
    // A discarded space gives its storage up for none: it records nothing more.
    REQUIRE(recovery.on_sent(QuicSpace::Handshake, packet(0U, 0U), events) == QuicRecoveryError::None);
    CHECK(recovery.stored(QuicSpace::Handshake) == 1U);
    CHECK_FALSE(recovery.discarded(QuicSpace::Handshake));
    storage = Span<QuicSentEntry>();
    CHECK_FALSE(recovery.swap_storage(QuicSpace::Handshake, storage));
    REQUIRE(recovery.discard(QuicSpace::Handshake, 42U * kMs, events));
    CHECK(recovery.discarded(QuicSpace::Handshake));
    CHECK_FALSE(recovery.discarded(app));
    CHECK(recovery.stored(QuicSpace::Handshake) == 0U);
    REQUIRE(recovery.swap_storage(QuicSpace::Handshake, storage));
    CHECK(storage.data() == handshake);
    CHECK(recovery.storage_size(QuicSpace::Handshake) == 0U);
    CHECK_FALSE(recovery.can_send(QuicSpace::Handshake));
    CHECK_FALSE(recovery.can_send_data(QuicSpace::Handshake));
    CHECK(recovery.on_sent(QuicSpace::Handshake, packet(1U, 43U * kMs), events) == QuicRecoveryError::Discarded);
}
