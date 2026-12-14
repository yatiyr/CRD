// crd-net -- a QUIC path's sending state (NET-PATH; docs/design/network-foundation.md#multipath): what start()
// builds and refuses, each recovery event's meaning (a lost PMTU probe and a handover's loss are no congestion
// signal, a spurious loss's data was delivered), the trains its pacer counts and a train probe's loss that reduces
// nothing, a burst bounded by half the flight that last ran out of data, ECN validation and CE, the PMTU search's
// size reaching the controller, persistent congestion, a rebinding that keeps the state and a restart, a live policy
// swap, delivery samples spaced by the peer's receive times (never a handover's), the handover schedule and learning,
// the pacer's timer, a Retry's reset, two paths' controls never touching each other, and the storage reserve() takes:
// sized to the controller built, a learner only for a path that learns, a larger controller's swap and every refusal
// changing nothing.

#include "ingress_fixture.hpp"

#include <crd/net/quic_path_control.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using namespace crd::net;
using crd::net::testing::CountingAllocator;

constexpr u64 kMs = 1000000U;
constexpr u64 kSecond = 1000U * kMs;

QuicPath path_v4(u8 last, crd::u16 port = 4433U)
{
    return QuicPath{0U, Endpoint{IpAddress::v4(192, 0, 2, last), port}};
}

QuicPath path_v6()
{
    const u8 bytes[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    return QuicPath{0U, Endpoint{IpAddress::v6(bytes), 4433U}};
}

QuicSentPacket packet(u64 number, u64 sent_ns, u32 bytes = 1200U, Ecn ecn = Ecn::NotEct)
{
    QuicSentPacket sent;
    sent.number = number;
    sent.sent_ns = sent_ns;
    sent.bytes = bytes;
    sent.ack_eliciting = true;
    sent.in_flight = true;
    sent.ecn = ecn;
    return sent;
}

QuicRtt rtt_of(u64 rtt_ns)
{
    QuicRtt rtt;
    rtt.latest_ns = rtt_ns;
    rtt.adjusted_ns = rtt_ns;
    rtt.min_ns = rtt_ns;
    rtt.smoothed_ns = rtt_ns;
    rtt.variance_ns = rtt_ns / 2U;
    rtt.first_sample_ns = rtt_ns;
    return rtt;
}

QuicAck ack_of(u64 largest, u64 ect0, u64 ce)
{
    QuicAck ack;
    ack.largest = largest;
    ack.ecn = true;
    ack.ect0 = ect0;
    ack.ce = ce;
    return ack;
}

QuicAckOutcome outcome_of(u64 ect0, u64 newest_sent_ns)
{
    QuicAckOutcome outcome;
    outcome.advanced = true;
    outcome.acked_packets = ect0;
    outcome.ect0_packets = ect0;
    outcome.newest_sent_ns = newest_sent_ns;
    return outcome;
}

// Reserves `config`'s storage on `control` from the default allocator, then starts it, as the connection does.
bool begin(QuicPathControl& control, const QuicPathControlConfig& config, const QuicPath& path, u64 entropy,
           CongestionCoupling* coupling = nullptr)
{
    return control.reserve(*crd::memory::default_allocator(), config.congestion, config.handover_learning) &&
           control.start(config, path, entropy, coupling);
}

// Sends `packet` on `control` as the connection does: stamped, then counted in flight.
void send(QuicPathControl& control, QuicSentPacket& sent, u64 in_flight, u64 now_ns)
{
    sent.delivery = control.stamp(sent.bytes, in_flight + sent.bytes, now_ns);
    control.on_sent(QuicSpace::Application, sent, true, in_flight + sent.bytes, rtt_of(50U * kMs), kNeverNs, now_ns);
}

struct Two
{
    QuicPathControl a;
    QuicPathControl b;

    explicit Two(const QuicPathControlConfig& config = QuicPathControlConfig{})
    {
        REQUIRE(begin(a, config, path_v4(1), 1U));
        REQUIRE(begin(b, config, path_v4(2), 2U));
    }
};
} // namespace

TEST_CASE("A path control starts from its configuration and refuses what it cannot build", "[path_control]")
{
    QuicPathControl control;
    CHECK_FALSE(control.started());
    QuicPathControlConfig invalid;
    invalid.congestion.minimum_packets = 0U;
    CHECK_FALSE(begin(control, invalid, path_v4(1), 1U));
    QuicPathControlConfig small;
    small.base_datagram_bytes = 1100U;
    CHECK_FALSE(begin(control, small, path_v4(1), 1U));
    QuicPathControlConfig inverted;
    inverted.base_datagram_bytes = 1400U;
    inverted.max_datagram_bytes = 1300U;
    CHECK_FALSE(begin(control, inverted, path_v4(1), 1U));
    CHECK_FALSE(control.started());

    QuicPathControlConfig config;
    config.congestion.algorithm = CongestionAlgorithm::Prague;
    config.base_datagram_bytes = kQuicIpv6BaseDatagram;
    config.handover = HandoverSchedule{15U * kSecond, 12U * kSecond, 100U * kMs, 100U * kMs};
    REQUIRE(begin(control, config, path_v4(1), 1U));
    CHECK(control.started());
    CHECK(control.path() == path_v4(1));
    CHECK(control.datagram_bytes() == kQuicPmtuFloor); // the base is confirmed by a probe first (RFC 8899)
    CHECK(control.path_mtu().state() == QuicPmtuState::Base);
    CHECK(control.congestion().algorithm() == CongestionAlgorithm::Prague);
    CHECK(control.marking(0U, 300U * kMs) == Ecn::Ect1); // Prague marks ECT(1) while testing
    CHECK(control.handover() == config.handover);
    CHECK(control.covered(12U * kSecond));
    CHECK_FALSE(control.covered(6U * kSecond));
    CHECK(control.pace_timer_ns() == kNeverNs);

    // Started again: the old state goes, the new configuration's comes.
    QuicPathControlConfig plain;
    plain.ecn = false;
    REQUIRE(begin(control, plain, path_v4(3), 1U));
    CHECK(control.congestion().algorithm() == CongestionAlgorithm::Cubic);
    CHECK(control.marking(0U, 300U * kMs) == Ecn::NotEct);
    CHECK(control.ecn().state() == QuicEcnState::Off);
    CHECK(control.handover().period_ns == 0U);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor);
}

TEST_CASE("A path control's coupled controller is its coupling's member through starts, swaps, moves and resets",
          "[path_control][multipath][coupled]")
{
    CongestionCoupling coupling;
    QuicPathControlConfig config;
    config.congestion.algorithm = CongestionAlgorithm::NewReno;
    config.congestion.coupled = true;
    {
        QuicPathControl first;
        QuicPathControl second;
        REQUIRE(begin(first, config, path_v4(1), 1U, &coupling));
        CHECK(coupling.members() == 1U);
        REQUIRE(begin(second, config, path_v4(2), 2U, &coupling));
        CHECK(coupling.members() == 2U);
        REQUIRE(begin(first, config, path_v4(1), 3U, &coupling)); // started again: the old controller left
        CHECK(coupling.members() == 2U);

        CongestionPolicy cubic;
        REQUIRE(second.set_congestion(cubic, 4U));
        CHECK(coupling.members() == 1U);
        REQUIRE(second.set_congestion(config.congestion, 5U));
        CHECK(coupling.members() == 2U);
        CHECK(second.congestion().algorithm() == CongestionAlgorithm::NewReno);
        second.restart(path_v4(9), QuicPathSizes{}, 6U);
        first.reset(0U);
        CHECK(coupling.members() == 2U);

        QuicPathControl alone; // no coupling: the same policy builds a lone controller
        REQUIRE(begin(alone, config, path_v4(3), 7U));
        CHECK(coupling.members() == 2U);
    }
    CHECK(coupling.members() == 0U); // each control's destruction took its controller out
}

TEST_CASE("A path's loss reduces its own window and no other path's", "[path_control][multipath]")
{
    Two two;
    const u64 initial = two.a.congestion().window();
    REQUIRE(initial == two.b.congestion().window());
    QuicSentPacket sent = packet(0U, 10U * kMs);
    send(two.a, sent, 0U, 10U * kMs);
    const QuicPathSignals signals = two.a.on_lost(QuicSpace::Application, sent, 100U * kMs);
    CHECK_FALSE(signals.handover_loss);
    CHECK_FALSE(signals.handover_lock);
    CHECK(two.a.congestion().window() < initial);
    CHECK(two.a.delivery().lost() == sent.bytes);
    CHECK(two.b.congestion().window() == initial);
    CHECK(two.b.delivery().lost() == 0U);

    // A spurious loss: its data was delivered after all, and the reduction it alone made is undone.
    two.a.on_spurious(QuicSpace::Application, sent, 100U * kMs, 120U * kMs);
    CHECK(two.a.delivery().delivered() == sent.bytes);
    CHECK(two.b.delivery().delivered() == 0U);
    CHECK(two.a.congestion().window() == initial);
    CHECK(two.a.congestion().state().undone == 1U);

    // Persistent congestion collapses one path's window to its floor.
    QuicLoss persistent;
    persistent.persistent_congestion = true;
    two.b.end_detection(persistent, QuicRtt{}, 200U * kMs);
    CHECK(two.b.congestion().window() == 2U * kQuicPmtuFloor);
    CHECK(two.a.congestion().window() > 2U * kQuicPmtuFloor);

    // Recovery started over (a Retry): congestion control does too.
    two.b.reset(300U * kMs);
    CHECK(two.b.congestion().window() == initial);
}

TEST_CASE("A path's delivery samples read the peer's receive times, and not a handover's", "[path_control]")
{
    // A warm packet the peer received at 5 ms on its clock, acknowledged at 10 ms; one sent at 12 ms that it received
    // 38 ms after the warm one, whose ACK a drained return queue brought only 30 ms after the warm one's.
    const auto end_frame = [](QuicPathControl& control, u64 now_ns)
    {
        const QuicPathSignals signals =
            control.on_ack_end(QuicSpace::Application, QuicAck{}, QuicAckOutcome{}, rtt_of(10U * kMs), 0U, now_ns);
        CHECK_FALSE(signals.ecn_signal);
    };
    const auto interval = [&](bool handover)
    {
        QuicPathControl control;
        REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
        QuicSentPacket warm = packet(0U, 0U);
        send(control, warm, 0U, 0U);
        control.on_ack_begin();
        control.on_acked(QuicSpace::Application, warm, 5U * kMs, 10U * kMs);
        end_frame(control, 10U * kMs);
        QuicSentPacket later = packet(1U, 12U * kMs);
        later.handover = handover;
        send(control, later, warm.bytes, 12U * kMs);
        control.on_ack_begin();
        control.on_acked(QuicSpace::Application, later, 43U * kMs, 40U * kMs);
        end_frame(control, 40U * kMs);
        return control.delivery().sample().interval_ns;
    };
    const u64 received = interval(false);
    CHECK(received + (u64{1} << kDeliveryReceiveShift) > 38U * kMs); // whole 1,024 ns ticks
    CHECK(received < 38U * kMs + (u64{1} << kDeliveryReceiveShift));
    CHECK(interval(true) == 30U * kMs); // a scheduled handover may have held it: the ACK interval alone
}

TEST_CASE("A lost PMTU probe and a handover's loss are no congestion signal", "[path_control][multipath]")
{
    QuicPathControlConfig config;
    config.handover = HandoverSchedule{15U * kSecond, 12U * kSecond, 100U * kMs, 100U * kMs};
    Two two(config);
    const u64 initial = two.a.congestion().window();

    const u32 probe = two.a.probe(0U, false);
    REQUIRE(probe > kQuicPmtuFloor);
    two.a.on_probe_sent(probe);
    QuicSentPacket probed = packet(0U, 1U * kMs, probe);
    probed.path_probe = true;
    const QuicPathSignals lost_probe = two.a.on_lost(QuicSpace::Application, probed, 50U * kMs);
    CHECK_FALSE(lost_probe.handover_loss);
    CHECK(two.a.congestion().window() == initial);
    CHECK(two.a.path_mtu().counters().probes_lost == 1U);
    CHECK(two.b.path_mtu().counters().probes_sent == 0U);
    CHECK(two.b.path_mtu().counters().probes_lost == 0U);

    QuicSentPacket covered = packet(1U, 12U * kSecond);
    covered.handover = two.b.covered(covered.sent_ns);
    REQUIRE(covered.handover);
    send(two.b, covered, 0U, covered.sent_ns);
    const QuicPathSignals lost_covered = two.b.on_lost(QuicSpace::Application, covered, 12U * kSecond + 50U * kMs);
    CHECK(lost_covered.handover_loss);
    CHECK(two.b.congestion().window() == initial);
    CHECK(two.b.delivery().lost() == 0U);
}

TEST_CASE("A path's trains are what leaves at one instant, and a train probe's loss reduces nothing",
          "[path_control][net-path]")
{
    QuicPathControl control;
    REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
    const u64 initial = control.congestion().window();
    REQUIRE(initial == 12000U);
    // Eleven datagrams in one turn record 0, 1200, ... 12000 bytes before them, as QuicConnection records them; a
    // datagram of a later turn starts a train.
    QuicSentPacket sent[12];
    for (u64 n = 0U; n < 11U; ++n)
    {
        sent[n] = packet(n, kMs);
        sent[n].train = static_cast<u32>(control.train(kMs));
        CHECK(sent[n].train == n * 1200U);
        send(control, sent[n], n * 1200U, kMs);
    }
    CHECK(control.train(kMs) == 13200U);
    CHECK(control.train(2U * kMs) == 0U);
    sent[11] = packet(11U, 2U * kMs);
    sent[11].train = static_cast<u32>(control.train(2U * kMs));
    send(control, sent[11], 13200U, 2U * kMs);
    CHECK(control.train(2U * kMs) == 1200U);

    // The eleventh left past the proven train (the initial window's 12000 bytes): its loss is a probe's, which
    // starts no congestion event and teaches the train cap; one within the initial window reduces the window.
    static_cast<void>(control.on_lost(QuicSpace::Application, sent[10], 60U * kMs));
    CHECK(control.congestion().window() == initial);
    CHECK(control.congestion().state().reductions == 0U);
    CHECK(control.congestion().state().train_cap == initial);
    static_cast<void>(control.on_lost(QuicSpace::Application, sent[4], 61U * kMs));
    CHECK(control.congestion().state().reductions == 1U);
    CHECK(control.congestion().window() < initial);
}

TEST_CASE("A path's burst past the initial window is at most half the flight that last ran out of data",
          "[path_control][net-path]")
{
    QuicPathControlConfig config;
    config.congestion.algorithm = CongestionAlgorithm::Prague; // its burst is 250 us of its rate from the first RTT
    config.ecn = false;
    QuicPathControl control;
    REQUIRE(begin(control, config, path_v4(1), 1U));
    const u64 initial = control.congestion().window();
    const QuicRtt rtt = rtt_of(50000U);
    // Sent as send() does, at this RTT.
    const auto go = [&](QuicSentPacket& sent, u64 in_flight, u64 now_ns)
    {
        sent.delivery = control.stamp(sent.bytes, in_flight + sent.bytes, now_ns);
        control.on_sent(QuicSpace::Application, sent, true, in_flight + sent.bytes, rtt, kNeverNs, now_ns);
    };
    const auto sample = [&](u64 now_ns)
    {
        control.on_ack_begin();
        QuicAck ack;
        ack.largest = 0U;
        static_cast<void>(control.on_ack_end(QuicSpace::Application, ack, outcome_of(1U, kMs), rtt, 0U, now_ns));
    };
    QuicSentPacket first = packet(0U, kMs);
    go(first, 0U, kMs);
    sample(kMs + 50000U);
    const u64 full = control.congestion().burst(rtt);
    REQUIRE(full > 8U * initial);
    CHECK(control.burst(rtt) == full); // no flight has run out of data yet

    // The flight ran out of data at four initial windows: two trains of two.
    control.on_app_limited(4U * initial);
    CHECK(control.burst(rtt) == 2U * initial);
    // The pacer holds a turn to it: a full pacer lets 2 initial windows go at one instant, the last into debt.
    u64 now = 10U * kMs;
    u64 turn = 0U;
    for (u64 number = 1U; control.release_ns(now, rtt) <= now; ++number)
    {
        QuicSentPacket sent = packet(number, now);
        go(sent, 0U, now);
        turn += sent.bytes;
        REQUIRE(turn <= 4U * initial);
    }
    CHECK(turn >= 2U * initial);
    CHECK(turn < 2U * initial + 1200U);
    // A flight under two initial windows bursts the initial window; a larger one sent since raises the bound.
    control.on_app_limited(initial);
    CHECK(control.burst(rtt) == initial);
    QuicSentPacket larger = packet(100U, 20U * kMs);
    go(larger, 6U * initial - 1200U, 20U * kMs);
    CHECK(control.burst(rtt) == 3U * initial);
    QuicSentPacket largest = packet(101U, 20U * kMs);
    go(largest, 2U * full, 20U * kMs);
    CHECK(control.burst(rtt) == control.congestion().burst(rtt));

    // A live swap keeps the flight; a policy before version 8 keeps the controller's burst.
    control.on_app_limited(4U * initial);
    REQUIRE(control.burst(rtt) == 2U * initial);
    REQUIRE(control.set_congestion(config.congestion, 5U));
    sample(25U * kMs);
    REQUIRE(control.congestion().burst(rtt) > 8U * initial);
    CHECK(control.burst(rtt) == 2U * initial);
    CongestionPolicy before_eight = config.congestion;
    before_eight.version = 7U;
    REQUIRE(control.set_congestion(before_eight, 6U));
    sample(26U * kMs);
    REQUIRE(control.congestion().burst(rtt) > 8U * initial);
    CHECK(control.burst(rtt) == control.congestion().burst(rtt));
    REQUIRE(control.set_congestion(config.congestion, 7U));
    sample(27U * kMs);
    CHECK(control.burst(rtt) == 2U * initial);

    // A reset forgets the flight, as a restart does.
    control.reset(30U * kMs);
    QuicSentPacket again = packet(0U, 31U * kMs);
    go(again, 0U, 31U * kMs);
    sample(31U * kMs + 50000U);
    CHECK(control.burst(rtt) == control.congestion().burst(rtt));
    CHECK(control.burst(rtt) > 8U * initial);
    control.on_app_limited(4U * initial);
    control.restart(path_v4(2), QuicPathSizes{}, 2U);
    QuicSentPacket moved = packet(0U, 40U * kMs);
    go(moved, 0U, 40U * kMs);
    sample(40U * kMs + 50000U);
    CHECK(control.burst(rtt) == control.congestion().burst(rtt));
    QuicPathControlConfig seven = config;
    seven.congestion.version = 7U;
    REQUIRE(begin(control, seven, path_v4(3), 3U)); // and so does a path started under one
    QuicSentPacket old = packet(0U, 50U * kMs);
    go(old, 0U, 50U * kMs);
    sample(50U * kMs + 50000U);
    control.on_app_limited(4U * initial);
    REQUIRE(control.congestion().burst(rtt) > 8U * initial);
    CHECK(control.burst(rtt) == control.congestion().burst(rtt));
}

TEST_CASE("A path's ECN validation and CE are its own", "[path_control][multipath]")
{
    Two two;
    const u64 initial = two.a.congestion().window();
    for (u64 number = 0U; number < 3U; ++number)
    {
        REQUIRE(two.a.marking(number * kMs, 300U * kMs) == Ecn::Ect0);
        QuicSentPacket sent = packet(number, number * kMs, 1200U, Ecn::Ect0);
        send(two.a, sent, number * 1200U, number * kMs);
    }
    two.a.on_ack_begin();
    QuicPathSignals signals = two.a.on_ack_end(QuicSpace::Application, ack_of(2U, 3U, 0U), outcome_of(3U, 2U * kMs),
                                               rtt_of(50U * kMs), 0U, 60U * kMs);
    CHECK_FALSE(signals.ecn_signal);
    CHECK(two.a.ecn().state() == QuicEcnState::Capable);
    CHECK(two.b.ecn().state() == QuicEcnState::Testing);

    QuicSentPacket marked = packet(3U, 70U * kMs, 1200U, Ecn::Ect0);
    send(two.a, marked, 0U, 70U * kMs);
    two.a.on_ack_begin();
    signals = two.a.on_ack_end(QuicSpace::Application, ack_of(3U, 3U, 1U), outcome_of(1U, 70U * kMs), rtt_of(50U * kMs),
                               0U, 130U * kMs);
    CHECK(signals.ecn_signal);
    CHECK(two.a.congestion().window() < initial);
    CHECK(two.b.congestion().window() == initial);

    // A path whose counts go missing fails validation and is marked no more; the other keeps testing.
    QuicSentPacket unreported = packet(0U, 1U * kMs, 1200U, Ecn::Ect0);
    send(two.b, unreported, 0U, 1U * kMs);
    QuicAck without;
    without.largest = 0U;
    two.b.on_ack_begin();
    QuicAckOutcome outcome = outcome_of(1U, 1U * kMs);
    static_cast<void>(two.b.on_ack_end(QuicSpace::Application, without, outcome, rtt_of(50U * kMs), 0U, 60U * kMs));
    CHECK(two.b.ecn().state() == QuicEcnState::Failed);
    CHECK(two.b.marking(70U * kMs, 300U * kMs) == Ecn::NotEct);
    CHECK(two.a.marking(140U * kMs, 300U * kMs) == Ecn::Ect0);
}

TEST_CASE("A path's MTU search sets its own datagram size", "[path_control][multipath]")
{
    Two two;
    const u32 probe = two.a.probe(0U, false);
    REQUIRE(probe > kQuicPmtuFloor);
    two.a.on_probe_sent(probe);
    QuicSentPacket probed = packet(0U, 1U * kMs, probe);
    probed.path_probe = true;
    two.a.on_acked(QuicSpace::Application, probed, kNeverNs, 50U * kMs);
    CHECK(two.a.path_mtu().size() == probe);
    CHECK(two.a.datagram_bytes() == kQuicPmtuFloor); // the controller hears it once the frame's detection ends
    two.a.on_ack_begin();
    static_cast<void>(
        two.a.on_ack_end(QuicSpace::Application, QuicAck{}, QuicAckOutcome{}, rtt_of(50U * kMs), 0U, 50U * kMs));
    CHECK(two.a.datagram_bytes() == probe);
    CHECK(two.b.datagram_bytes() == kQuicPmtuFloor);

    // The peer's ceiling is each path's, and a move keeps it.
    two.b.limit(1300U);
    CHECK(two.b.path_mtu().ceiling() == 1300U);
    CHECK(two.a.path_mtu().ceiling() == kQuicDefaultMaxDatagram);
    two.b.restart(path_v4(9), QuicPathSizes{}, 3U);
    CHECK(two.b.path_mtu().ceiling() == 1300U);

    // A Packet Too Big quoting a packet of the path lowers no other path's search.
    const u64 before = two.b.path_mtu().counters().hints + two.b.path_mtu().counters().hints_ignored;
    two.a.on_too_big(probe, kQuicPmtuFloor + 8U, 60U * kMs);
    CHECK(two.a.path_mtu().counters().hints + two.a.path_mtu().counters().hints_ignored == 1U);
    CHECK(two.b.path_mtu().counters().hints + two.b.path_mtu().counters().hints_ignored == before);
    CHECK(two.a.datagram_bytes() == two.a.path_mtu().size());
}

TEST_CASE("A rebinding keeps a path's state and a restart starts every part over", "[path_control][multipath]")
{
    QuicPathControlConfig config;
    config.handover = HandoverSchedule{15U * kSecond, 12U * kSecond, 100U * kMs, 100U * kMs};
    QuicPathControl control;
    REQUIRE(begin(control, config, path_v4(1), 1U));
    const u64 initial = control.congestion().window();
    QuicSentPacket sent = packet(0U, 10U * kMs);
    send(control, sent, 0U, 10U * kMs);
    static_cast<void>(control.on_lost(QuicSpace::Application, sent, 100U * kMs));
    const u64 reduced = control.congestion().window();
    REQUIRE(reduced < initial);

    control.bind(path_v4(1, 5000U)); // a NAT rebinding: only the port changed
    CHECK(control.path() == path_v4(1, 5000U));
    CHECK(control.congestion().window() == reduced);
    CHECK(control.handover() == config.handover);

    control.arm_pace(500U * kMs);
    control.restart(path_v6(), QuicPathSizes{kQuicIpv6BaseDatagram}, 2U); // another address: everything starts over
    CHECK(control.path() == path_v6());
    CHECK(control.congestion().window() == initial);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor);
    CHECK(control.path_mtu().state() == QuicPmtuState::Base); // the new family's base, to confirm
    CHECK(control.delivery().lost() == 0U);
    CHECK(control.handover().period_ns == 0U); // the schedule was the old link's
    CHECK(control.ecn().state() == QuicEcnState::Testing);
    CHECK(control.pace_timer_ns() == kNeverNs);
}

TEST_CASE("A restart takes the sizes of the path it moves to, a relayed one's searched only where its relay probes",
          "[path_control][multipath][relayed-quic]")
{
    QuicPathControl control;
    REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
    REQUIRE(control.path_mtu().state() == QuicPmtuState::Searching); // from 1200 bytes, IPv4's base
    REQUIRE(control.path_mtu().ceiling() == kQuicDefaultMaxDatagram);
    // The direct path's search proved a size: nothing of it is the next path's.
    const u32 probe = control.probe(0U, false);
    REQUIRE(probe > kQuicPmtuFloor);
    control.on_probe_sent(probe);
    QuicSentPacket probed = packet(0U, 1U * kMs, probe);
    probed.path_probe = true;
    send(control, probed, 0U, probed.sent_ns);
    control.on_acked(QuicSpace::Application, probed, kNeverNs, 30U * kMs);
    REQUIRE(control.path_mtu().size() == probe);

    // A relayed socket through a server that took DONT-FRAGMENT (S92 decision 2): searched from the floor, up to the
    // most a probe's Send indication carries.
    control.restart(path_v4(5), QuicPathSizes{kQuicPmtuFloor, 1400U, true}, 5U);
    CHECK(control.path_mtu().state() == QuicPmtuState::Searching);
    CHECK(control.path_mtu().ceiling() == 1400U);
    CHECK(control.path_mtu().size() == kQuicPmtuFloor);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor);
    CHECK(control.path_mtu().counters().probes_acked == 0U);
    const u32 relayed_probe = control.probe(0U, false);
    CHECK(relayed_probe > kQuicPmtuFloor);
    CHECK(relayed_probe <= 1400U);

    // A relayed socket's sizes (S92): its most 4 bytes under the slot, its base kept, nothing searched.
    const u32 relayed_most = kQuicDefaultMaxDatagram - 4U;
    control.restart(path_v4(2), QuicPathSizes{kQuicPmtuFloor, relayed_most, false}, 2U);
    CHECK(control.path_mtu().state() == QuicPmtuState::Disabled);
    CHECK(control.path_mtu().ceiling() == relayed_most);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor);
    // A base above the most is held to it.
    control.restart(path_v4(3), QuicPathSizes{kQuicIpv6BaseDatagram, kQuicPmtuFloor + 8U, false}, 3U);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor + 8U);

    // Back to a direct socket: the search and the whole slot return, under the peer's ceiling.
    control.limit(1400U);
    control.restart(path_v4(4), QuicPathSizes{}, 4U);
    CHECK(control.path_mtu().state() == QuicPmtuState::Searching);
    CHECK(control.path_mtu().ceiling() == 1400U);
    CHECK(control.datagram_bytes() == kQuicPmtuFloor);
}

TEST_CASE("A path's policy swaps live and its ECN codepoint follows", "[path_control]")
{
    QuicPathControl control;
    REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
    QuicSentPacket sent = packet(0U, 10U * kMs);
    send(control, sent, 0U, 10U * kMs);
    static_cast<void>(control.on_lost(QuicSpace::Application, sent, 100U * kMs));
    const u64 window = control.congestion().window();

    CongestionPolicy invalid;
    invalid.minimum_packets = 0U;
    CHECK_FALSE(control.set_congestion(invalid, 2U));
    CHECK(control.congestion().algorithm() == CongestionAlgorithm::Cubic);

    CongestionPolicy prague;
    prague.algorithm = CongestionAlgorithm::Prague;
    REQUIRE(control.set_congestion(prague, 2U));
    CHECK(control.congestion().algorithm() == CongestionAlgorithm::Prague);
    CHECK(control.congestion().window() == window);
    CHECK(control.marking(120U * kMs, 300U * kMs) == Ecn::Ect1);
    // A move restarts on the swapped policy.
    control.restart(path_v4(2), QuicPathSizes{}, 3U);
    CHECK(control.congestion().algorithm() == CongestionAlgorithm::Prague);
}

TEST_CASE("A path's handover schedule and learning exclude each other", "[path_control]")
{
    QuicPathControl control;
    REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
    CHECK_FALSE(control.set_handover(HandoverSchedule{kHandoverMinPeriodNs / 2U, 0U, 0U, 0U}));
    CHECK_FALSE(control.set_handover_learning(HandoverLearning{15U * kSecond, 15U * kSecond, 0U}));
    const HandoverSchedule schedule{15U * kSecond, 12U * kSecond, 100U * kMs, 100U * kMs};
    REQUIRE(control.set_handover(schedule));
    CHECK(control.handover() == schedule);
    const HandoverLearning learning{15U * kSecond, 100U * kMs, 100U * kMs};
    REQUIRE(control.set_handover_learning(learning));
    CHECK(control.handover().period_ns == 0U); // learning clears the schedule in force
    CHECK(control.handover_learning() == learning);
    REQUIRE(control.set_handover(schedule));
    CHECK(control.handover_learning().period_ns == 0U); // an authored schedule ends learning
    REQUIRE(control.set_handover(HandoverSchedule{}));
    CHECK_FALSE(control.covered(12U * kSecond));
}

TEST_CASE("A path's pacer timer keeps the earliest release, and an uncounted packet leaves the pacer", "[path_control]")
{
    QuicPathControl control;
    REQUIRE(begin(control, QuicPathControlConfig{}, path_v4(1), 1U));
    control.arm_pace(300U);
    control.arm_pace(500U);
    CHECK(control.pace_timer_ns() == 300U);
    control.arm_pace(200U);
    CHECK(control.pace_timer_ns() == 200U);
    control.disarm_pace();
    CHECK(control.pace_timer_ns() == kNeverNs);

    const QuicRtt rtt = rtt_of(50U * kMs);
    const u64 now = 10U * kMs;
    const u64 open = control.release_ns(now, rtt);
    QuicSentPacket probe = packet(0U, now);
    probe.off_path = true;
    control.on_sent(QuicSpace::Application, probe, false, 0U, rtt, kNeverNs, now); // a path validation's: not counted
    CHECK(control.release_ns(now, rtt) == open);
    u64 in_flight = 0U;
    u64 number = 1U;
    while (control.release_ns(now, rtt) <= now && number < 1000U)
    {
        QuicSentPacket sent = packet(number++, now);
        send(control, sent, in_flight, now);
        in_flight += sent.bytes;
    }
    CHECK(control.release_ns(now, rtt) > now); // the burst spent, the pacer holds the next
}

TEST_CASE("A path's storage is the controller it builds, a learner only while one is asked for, and every refusal "
          "changes nothing", "[path_control][memory]")
{
    CountingAllocator allocator;
    const QuicPathControlConfig config; // CUBIC, no learning
    {
        QuicPathControl control;
        CHECK_FALSE(control.start(config, path_v4(1), 1U)); // nothing reserved: start() never allocates
        CongestionPolicy invalid;
        invalid.minimum_packets = 0U;
        CHECK_FALSE(control.reserve(allocator, invalid, HandoverLearning{}));
        CHECK(allocator.calls() == 0U);
        allocator.refuse_after(0U);
        CHECK_FALSE(control.reserve(allocator, config.congestion, HandoverLearning{}));
        allocator.refuse_after(~crd::usize{0});
        REQUIRE(control.reserve(allocator, config.congestion, HandoverLearning{}));
        CHECK(control.held_bytes() == congestion_bytes(config.congestion));
        CHECK(congestion_bytes(config.congestion) * 3U < kCongestionSlotBytes); // CUBIC holds under a third of GCC's
        QuicPathControlConfig learning = config;
        learning.handover_learning = HandoverLearning{15U * kSecond, 100U * kMs, 100U * kMs};
        CHECK_FALSE(control.start(learning, path_v4(1), 1U)); // a learning path needs its learner reserved
        const crd::usize calls = allocator.calls();
        REQUIRE(control.start(config, path_v4(1), 1U));
        CHECK(allocator.calls() == calls);

        // A swap to GCC takes a block of its size and frees CUBIC's; a refused one keeps the controller as it was.
        CongestionPolicy gcc;
        gcc.algorithm = CongestionAlgorithm::Gcc;
        gcc.version = kCongestionInterfaceVersion;
        const u64 window = control.congestion().window();
        allocator.refuse_after(allocator.calls());
        CHECK_FALSE(control.set_congestion(gcc, 2U));
        CHECK(control.congestion().algorithm() == CongestionAlgorithm::Cubic);
        CHECK(control.congestion().window() == window);
        CHECK(control.held_bytes() == congestion_bytes(config.congestion));
        allocator.refuse_after(~crd::usize{0});
        REQUIRE(control.set_congestion(gcc, 2U));
        CHECK(control.congestion().algorithm() == CongestionAlgorithm::Gcc);
        CHECK(control.held_bytes() == congestion_bytes(gcc));
        CHECK(allocator.live() == 1U);
        // Back to CUBIC: built in GCC's storage, which it fits.
        const crd::usize before_cubic = allocator.calls();
        REQUIRE(control.set_congestion(config.congestion, 3U));
        CHECK(allocator.calls() == before_cubic);
        CHECK(control.congestion().algorithm() == CongestionAlgorithm::Cubic);

        // A larger controller's storage reserved beside a started one waits for the swap, or goes with unreserve().
        CongestionPolicy scream;
        scream.algorithm = CongestionAlgorithm::Scream;
        scream.version = kCongestionInterfaceVersion;
        QuicPathControl small;
        REQUIRE(small.reserve(allocator, config.congestion, HandoverLearning{}));
        REQUIRE(small.start(config, path_v4(2), 4U));
        REQUIRE(small.reserve(allocator, scream, HandoverLearning{}));
        CHECK(small.held_bytes() == congestion_bytes(config.congestion) + congestion_bytes(scream));
        small.unreserve();
        CHECK(small.held_bytes() == congestion_bytes(config.congestion));
        REQUIRE(small.reserve(allocator, scream, HandoverLearning{}));
        const crd::usize before_swap = allocator.calls();
        REQUIRE(small.set_congestion(scream, 5U));
        CHECK(allocator.calls() == before_swap); // the waiting block was used
        CHECK(small.held_bytes() == congestion_bytes(scream));

        // The learner: taken the first time one learns (a refusal learns nothing), then kept.
        const HandoverLearning learn{15U * kSecond, 100U * kMs, 100U * kMs};
        allocator.refuse_after(allocator.calls());
        CHECK_FALSE(control.set_handover_learning(learn));
        CHECK(control.handover_learning().period_ns == 0U);
        allocator.refuse_after(~crd::usize{0});
        REQUIRE(control.set_handover_learning(learn));
        CHECK(control.held_bytes() > congestion_bytes(gcc));
        const crd::usize learned = allocator.calls();
        REQUIRE(control.set_handover(HandoverSchedule{}));
        REQUIRE(control.set_handover_learning(learn));
        CHECK(allocator.calls() == learned);
        CHECK(control.allocations() == 3U); // CUBIC's, GCC's and the learner's; a refusal counts nothing
    }
    CHECK(allocator.live() == 0U);
}
