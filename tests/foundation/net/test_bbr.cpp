// crd-net -- BBRv3 (NET-PATH; docs/design/network-foundation.md#bbr, draft-ietf-ccwg-bbr-07): the controller and the
// delivery rate sampler driven as a connection drives them, over a simulated bottleneck (a rate, a drop-tail buffer,
// a propagation delay, random loss and a CE-marking queue): Startup finding the bottleneck rate and the round trip,
// Drain emptying the queue it built, ProbeBW cycling through its four phases with a short queue and a full link,
// ProbeRTT every ten seconds at half the BDP for at least 200 ms, a rate that halves and doubles followed, random loss
// under the threshold kept at full rate where CUBIC falls, a shallow buffer's losses bounding the inflight, an
// application-limited sender that lowers nothing, ECN marks treated as congestion, a spurious loss episode undone,
// persistent congestion, live swaps both ways, the policy rules, a deterministic run, a loaded return path read with
// the peer's receive times, and two-way traffic whose ACKs queue behind an echo server's data.

#include "bottleneck_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

namespace
{
using crd::u32;
using crd::u64;
using crd::usize;
using namespace crd::net;

constexpr u64 kMs = 1000000U;
constexpr u64 kSecond = 1000U * kMs;
constexpr u64 kMss = 1200U;
using crd::net::testing::Flow;
using crd::net::testing::kInfiniteData;

CongestionPolicy bbr_policy()
{
    CongestionPolicy policy;
    policy.algorithm = CongestionAlgorithm::Bbr;
    return policy;
}

// Bit `phase` set for every phase seen.
u32 bit(CongestionPhase phase)
{
    return u32{1} << static_cast<u32>(phase);
}

// 10 MB/s (80 Mbit/s), 40 ms round trip: a 400 KB BDP (333 packets), a buffer of one BDP.
constexpr u64 kRate = 10000000U;
constexpr u64 kOneWay = 20U * kMs;
constexpr u64 kBdp = kRate / 1000U * 40U;

} // namespace

TEST_CASE("BBR: the policy rules, the initial window and pacing before any sample", "[net][net-path][bbr]")
{
    CHECK(congestion_policy_valid(bbr_policy()));
    CongestionPolicy unpaced = bbr_policy();
    unpaced.pacing = false;
    CHECK_FALSE(congestion_policy_valid(unpaced));
    CongestionPolicy old = bbr_policy();
    old.version = 1U;
    CHECK_FALSE(congestion_policy_valid(old));
    CongestionPolicy cubic_v1;
    cubic_v1.version = 1U;
    CHECK(congestion_policy_valid(cubic_v1)); // a version 1 policy still runs
    CongestionPolicy none = bbr_policy();
    none.version = 0U;
    CHECK_FALSE(congestion_policy_valid(none));

    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    CHECK(path.ctl->algorithm() == CongestionAlgorithm::Bbr);
    CHECK(path.ctl->window() == 10U * kMss);
    const CongestionState state = path.ctl->state();
    CHECK(state.phase == CongestionPhase::SlowStart);
    CHECK(state.bandwidth == 0U);
    CHECK(state.min_rtt_ns == 0U);
    // InitPacingRate: 2.77 initial windows a round trip; 1 ms before a sample, the smoothed RTT after.
    QuicRtt rtt;
    CHECK(path.ctl->pacing_rate(rtt) == 10U * kMss * 1000U * 277U / 100U);
    rtt.sample(100U * kMs, 0U, true, 0U, 0U);
    CHECK(path.ctl->pacing_rate(rtt) == 10U * kMss * 10U * 277U / 100U);
    CHECK(path.ctl->burst(rtt) == 10U * kMss);
}

TEST_CASE("BBR: Startup finds the bottleneck and the round trip, Drain empties its queue, ProbeBW cycles",
          "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    u32 seen = 0U;
    u64 drain_left_ns = kNeverNs;
    path.run(2U * kSecond,
             [&]
             {
                 const CongestionState s = path.ctl->state();
                 seen |= bit(s.phase);
                 if (drain_left_ns == kNeverNs && (seen & bit(CongestionPhase::Drain)) != 0U &&
                     s.phase != CongestionPhase::Drain)
                 {
                     drain_left_ns = path.now;
                 }
             });
    const CongestionState s = path.ctl->state();
    CHECK((seen & bit(CongestionPhase::Drain)) != 0U);
    CHECK(drain_left_ns < kSecond); // Startup and Drain take a handful of round trips
    // The model: the bottleneck rate within 5%, the propagation round trip within a millisecond.
    CHECK(s.bandwidth >= kRate * 95U / 100U);
    CHECK(s.bandwidth <= kRate * 105U / 100U);
    CHECK(s.min_rtt_ns >= 40U * kMs);
    CHECK(s.min_rtt_ns <= 41U * kMs);
    // Startup's loss: a buffer of one BDP holds its overshoot, so nothing or little is dropped.
    CHECK(path.lost_bytes * 50U <= path.sent_bytes);

    // Steady state: the link stays full and the queue short.
    const u64 acked_before = path.acked_bytes;
    const u64 start = path.now;
    u64 queue_sum = 0U;
    u64 samples = 0U;
    path.run(start + 5U * kSecond,
             [&]
             {
                 queue_sum += path.queue_bytes();
                 ++samples;
                 seen |= bit(path.ctl->state().phase);
             });
    // ProbeBW's four phases, each probe 2 to 3 s apart (DOWN may last one ACK when Drain left no queue).
    CHECK((seen & bit(CongestionPhase::ProbeBwDown)) != 0U);
    CHECK((seen & bit(CongestionPhase::ProbeBwCruise)) != 0U);
    CHECK((seen & bit(CongestionPhase::ProbeBwRefill)) != 0U);
    CHECK((seen & bit(CongestionPhase::ProbeBwUp)) != 0U);
    const u64 goodput = (path.acked_bytes - acked_before) * kSecond / (path.now - start);
    CHECK(goodput >= kRate * 93U / 100U);
    CHECK(queue_sum / samples <= kBdp / 4U); // under a quarter of a BDP queued on average
    CHECK(path.lost_bytes * 100U <= path.sent_bytes);
}

TEST_CASE("BBR: ProbeRTT every ten seconds holds half the BDP for at least 200 ms, then the model resumes",
          "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    u64 entered_ns = kNeverNs;
    u64 left_ns = kNeverNs;
    u64 peak_window = 0U;
    u64 peak_in_flight = 0U;
    path.run(13U * kSecond,
             [&]
             {
                 const CongestionState s = path.ctl->state();
                 if (s.phase == CongestionPhase::ProbeRtt)
                 {
                     entered_ns = (entered_ns == kNeverNs) ? path.now : entered_ns;
                     peak_window = (s.window > peak_window) ? s.window : peak_window;
                 }
                 else if (entered_ns != kNeverNs && left_ns == kNeverNs)
                 {
                     left_ns = path.now;
                 }
                 if (entered_ns != kNeverNs && left_ns == kNeverNs && path.now > entered_ns + 50U * kMs)
                 {
                     peak_in_flight = (path.in_flight > peak_in_flight) ? path.in_flight : peak_in_flight;
                 }
             });
    REQUIRE(entered_ns != kNeverNs);
    CHECK(entered_ns >= 10U * kSecond);
    CHECK(entered_ns <= 11U * kSecond);
    REQUIRE(left_ns != kNeverNs);
    CHECK(left_ns - entered_ns >= 200U * kMs);
    CHECK(left_ns - entered_ns <= 400U * kMs);
    CHECK(peak_window <= kBdp / 2U + 4U * kMss);
    CHECK(peak_in_flight <= kBdp / 2U + 4U * kMss);
    const CongestionState s = path.ctl->state();
    CHECK(s.phase != CongestionPhase::ProbeRtt);
    CHECK(s.bandwidth >= kRate * 9U / 10U);
}

TEST_CASE("BBR: the model follows a bottleneck that halves and then doubles", "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    path.run(3U * kSecond);
    path.set_rate(kRate / 2U);
    path.run(12U * kSecond); // the max filter forgets the old rate within two ProbeBW cycles
    CHECK(path.ctl->state().bandwidth <= kRate / 2U * 105U / 100U);
    CHECK(path.ctl->state().bandwidth >= kRate / 2U * 90U / 100U);
    path.set_rate(kRate);
    const u64 before = path.acked_bytes;
    path.run(18U * kSecond); // ProbeBW_UP finds the new rate
    CHECK(path.ctl->state().bandwidth >= kRate * 90U / 100U);
    CHECK((path.acked_bytes - before) / 6U >= kRate * 80U / 100U);
}

TEST_CASE("BBR: random loss under the threshold keeps the rate, where CUBIC falls", "[net][net-path][bbr]")
{
    const auto goodput = [](const CongestionPolicy& policy)
    {
        Flow path(policy, kRate, kOneWay, kBdp);
        path.set_loss(10U); // 1%
        path.run(2U * kSecond);
        const u64 before = path.acked_bytes;
        path.run(12U * kSecond);
        return (path.acked_bytes - before) / 10U;
    };
    const u64 bbr = goodput(bbr_policy());
    const u64 cubic = goodput(CongestionPolicy{});
    // BBRv3 answers each lossy round by its short-term bounds, so 1% loss costs it about a fifth of the link (82% in
    // this run); CUBIC's window halves at each loss.
    CHECK(bbr >= kRate * 75U / 100U);
    CHECK(bbr > 3U * cubic);
}

TEST_CASE("BBR: a shallow buffer's losses bound the inflight and keep the loss rate low", "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp / 10U);
    path.run(2U * kSecond);
    const u64 sent = path.sent_bytes;
    const u64 lost = path.lost_bytes;
    const u64 acked = path.acked_bytes;
    path.run(12U * kSecond);
    // After Startup's overshoot: losses stay near the 2% the probes allow, and the link stays well used.
    CHECK((path.lost_bytes - lost) * 100U <= 3U * (path.sent_bytes - sent));
    CHECK((path.acked_bytes - acked) / 10U >= kRate * 85U / 100U);
    CHECK(path.ctl->state().reductions > 0U);
}

TEST_CASE("BBR: an application-limited sender lowers nothing, and a restart from idle paces at the model",
          "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    path.run(3U * kSecond);
    const u64 bandwidth = path.ctl->state().bandwidth;
    REQUIRE(bandwidth >= kRate * 9U / 10U);
    // A tenth of the rate for four seconds: app-limited samples cannot lower the estimate.
    path.set_data(path.sent_bytes);
    for (u64 t = 0U; t < 40U; ++t)
    {
        path.add_data(kRate / 100U);
        path.run(3U * kSecond + (t + 1U) * 100U * kMs);
    }
    const CongestionState s = path.ctl->state();
    CHECK(s.bandwidth >= bandwidth * 9U / 10U);
    // Bulk again: the link fills at once.
    path.set_data(kInfiniteData);
    const u64 before = path.acked_bytes;
    path.run(8U * kSecond);
    CHECK((path.acked_bytes - before) >= kRate * 85U / 100U);
}

TEST_CASE("BBR: ECN marks are congestion: Startup ends and the model's bounds fall", "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, 4U * kBdp);
    path.set_ce_queue(kBdp / 8U); // a queue past an eighth of a BDP marks
    u64 left_startup_ns = kNeverNs;
    path.run(4U * kSecond,
             [&]
             {
                 if (left_startup_ns == kNeverNs && path.ctl->state().phase != CongestionPhase::SlowStart &&
                     path.ctl->state().phase != CongestionPhase::Recovery)
                 {
                     left_startup_ns = path.now;
                 }
             });
    CHECK(path.marked > 0U);
    CHECK(path.dropped == 0U);
    REQUIRE(left_startup_ns != kNeverNs);
    CHECK(left_startup_ns < kSecond);
    CHECK(path.ctl->state().reductions > 0U);
    // The buffer is four BDPs deep, yet the marks keep the queue near their threshold.
    CHECK(path.max_queue <= 2U * kBdp);
    const u64 before = path.acked_bytes;
    u64 queue_sum = 0U;
    u64 samples = 0U;
    path.run(10U * kSecond,
             [&]
             {
                 queue_sum += path.queue_bytes();
                 ++samples;
             });
    CHECK(queue_sum / samples <= kBdp / 2U);
    CHECK((path.acked_bytes - before) / 6U >= kRate * 85U / 100U);
}

TEST_CASE("BBR: a spurious loss episode is undone, persistent congestion takes the minimum window",
          "[net][net-path][bbr]")
{
    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    path.run(3U * kSecond);
    const CongestionState before = path.ctl->state();
    REQUIRE(before.phase != CongestionPhase::Recovery);
    // A packet declared lost and then acknowledged: the episode's response is undone and recovery ends.
    CongestionPacket packet;
    packet.bytes = kMss;
    packet.number = 1U << 30U;
    packet.sent_ns = path.now;
    packet.space = QuicSpace::Application;
    packet.delivery.in_flight = path.in_flight;
    packet.delivery.lost = path.delivery.lost();
    path.ctl->on_lost(packet, path.now + 1U);
    CHECK(path.ctl->state().phase == CongestionPhase::Recovery);
    CHECK(path.ctl->state().recovery_start_ns == path.now + 1U);
    path.ctl->on_spurious(packet, path.now + 1U, path.now + 2U);
    const CongestionState undone = path.ctl->state();
    CHECK(undone.phase != CongestionPhase::Recovery);
    CHECK(undone.window >= before.window);
    CHECK(undone.undone == before.undone + ((undone.reductions > before.reductions) ? 1U : 0U));
    // A loss of a packet sent before the recovery began starts no new episode.
    const u64 reductions = undone.reductions;
    packet.sent_ns = path.now;
    path.ctl->on_lost(packet, path.now + 3U);
    CHECK(path.ctl->state().recovery_start_ns == path.now + 1U);
    CHECK(path.ctl->state().reductions == reductions);

    path.ctl->on_persistent_congestion(path.now + 4U);
    CHECK(path.ctl->window() == 2U * kMss);
    CHECK(path.ctl->state().reductions == reductions + 1U);
    // The next ACK frame lifts it to BBR's floor of four datagrams, and the run recovers its rate.
    path.run(path.now + 3U * kSecond);
    CHECK(path.ctl->window() >= 4U * kMss);
    CHECK(path.ctl->state().bandwidth >= kRate * 9U / 10U);
}

TEST_CASE("BBR: live swaps keep the window both ways, and the model starts from the delivery the sampler holds",
          "[net][net-path][bbr]")
{
    Flow path(CongestionPolicy{}, kRate, kOneWay, kBdp);
    path.run(2U * kSecond);
    const CongestionState cubic = path.ctl->state();
    path.swap(bbr_policy());
    CHECK(path.ctl->algorithm() == CongestionAlgorithm::Bbr);
    CHECK(path.ctl->window() == ((cubic.window > 4U * kMss) ? cubic.window : 4U * kMss));
    CHECK(path.ctl->state().reductions == cubic.reductions);
    CHECK(path.ctl->state().recovery_start_ns == cubic.recovery_start_ns);
    path.run(5U * kSecond);
    CHECK(path.ctl->state().bandwidth >= kRate * 9U / 10U);
    const CongestionState bbr = path.ctl->state();
    path.swap(CongestionPolicy{});
    CHECK(path.ctl->algorithm() == CongestionAlgorithm::Cubic);
    CHECK(path.ctl->window() == bbr.window);
    CHECK(path.ctl->state().slow_start_threshold == bbr.slow_start_threshold); // BBR left Startup: avoidance
    CHECK(path.ctl->state().phase != CongestionPhase::SlowStart);
    path.run(7U * kSecond);
    CHECK(path.acked_bytes > 0U);
}

TEST_CASE("BBR: one entropy gives one run, another moves the probe times; a Retry starts over",
          "[net][net-path][bbr]")
{
    const auto trace = [](u64 entropy)
    {
        Flow path(bbr_policy(), kRate, kOneWay, kBdp, entropy);
        u64 hash = 0xCBF29CE484222325U;
        path.run(6U * kSecond,
                 [&]
                 {
                     const CongestionState s = path.ctl->state();
                     hash = (hash ^ (s.window + static_cast<u64>(s.phase) * 7919U + s.bandwidth)) * 0x100000001B3U;
                 });
        return hash;
    };
    CHECK(trace(1U) == trace(1U));
    CHECK(trace(1U) != trace(2U));

    Flow path(bbr_policy(), kRate, kOneWay, kBdp);
    path.run(2U * kSecond);
    path.ctl->reset(path.now);
    const CongestionState s = path.ctl->state();
    CHECK(s.window == 10U * kMss);
    CHECK(s.phase == CongestionPhase::SlowStart);
    CHECK(s.bandwidth == 0U);
    CHECK(s.min_rtt_ns == 0U);
    CHECK(s.recovery_start_ns == kNeverNs);
}

TEST_CASE("BBR: a larger datagram moves the initial window and the floor with it", "[net][net-path][bbr]")
{
    CongestionSlot slot;
    DeliveryRateSampler delivery;
    CongestionController* ctl = make_congestion(bbr_policy(), kMss, nullptr, slot, delivery, 0U);
    REQUIRE(ctl != nullptr);
    ctl->set_max_datagram(1452U);
    CHECK(ctl->window() == 10U * 1452U);
    ctl->on_persistent_congestion(0U);
    CHECK(ctl->window() == 2U * 1452U);
    ctl->~CongestionController();
}

TEST_CASE("BBR: with the peer's receive times, a return path whose delay falls 35 ms in a round reads no bandwidth "
          "over the link",
          "[net][net-path][bbr]")
{
    // The 2.5 MB/s, 30 ms, 150 KB relay row of crd-net-quic-interop-ngtcp2, where the far end's upload queues ahead
    // of its ACKs and then drains, so they arrive at once (docs/sessions/2026-12-02-net-path-bbr-ack-path.md).
    constexpr u64 relay_rate = 2500000U;
    constexpr u64 relay_one_way = 15U * kMs;
    constexpr u64 relay_buffer = 150000U;
    constexpr u64 queue_peak = 35U * kMs;

    // The fixture: on a light flow, the round trip rises by the queue's 35 ms and the drain releases at one instant
    // ACKs whose round trips span that fall.
    {
        Flow path(CongestionPolicy{}, relay_rate, relay_one_way, relay_buffer);
        path.set_return_queue(0U, 200U * kMs, 100U * kMs, queue_peak);
        path.set_data(0U);
        u64 highest = 0U;
        u64 instant_ns = kNeverNs;
        u64 instant_high = 0U;
        u64 instant_low = kNeverNs;
        u64 widest = 0U; // the largest fall in round trip among the ACKs of one instant
        for (u64 t = 1U; t <= 400U; ++t)
        {
            path.add_data(kMss);
            path.run(t * 5U * kMs,
                     [&]
                     {
                         const u64 rtt = path.rtt.latest_ns;
                         highest = (rtt > highest) ? rtt : highest;
                         if (path.now != instant_ns)
                         {
                             instant_ns = path.now;
                             instant_high = 0U;
                             instant_low = kNeverNs;
                         }
                         instant_high = (rtt > instant_high) ? rtt : instant_high;
                         instant_low = (rtt < instant_low) ? rtt : instant_low;
                         widest = (instant_high - instant_low > widest) ? instant_high - instant_low : widest;
                     });
        }
        const u64 base = 2U * relay_one_way + kMss * kSecond / relay_rate;
        CHECK(highest > base + queue_peak - 5U * kMs);
        CHECK(highest <= base + queue_peak);
        CHECK(widest >= queue_peak - 5U * kMs);
    }

    // Four shapes that read 3.08 to 3.41 MB/s without receive times, in Startup and in ProbeBW: the queue's rise and
    // its period.
    struct Shape
    {
        u64 rise;
        u64 period;
        u64 first;
    };
    for (const Shape shape : {Shape{25U * kMs, 60U * kMs, 0U}, Shape{50U * kMs, 100U * kMs, 0U},
                              Shape{100U * kMs, 700U * kMs, 45U * kMs}, Shape{300U * kMs, 1700U * kMs, 0U}})
    {
        Flow path(bbr_policy(), relay_rate, relay_one_way, relay_buffer);
        path.set_return_queue(shape.first, shape.period, shape.rise, queue_peak);
        u64 peak = 0U;
        path.run(20U * kSecond,
                 [&]
                 {
                     const u64 bw = path.ctl->state().bandwidth;
                     peak = (bw > peak) ? bw : peak;
                 });
        CAPTURE(shape.rise, shape.period, peak);
        CHECK(peak <= relay_rate * 101U / 100U);
        CHECK(path.lost_bytes * 100U <= path.sent_bytes);
        CHECK(path.acked_bytes / 20U >= relay_rate * 94U / 100U);
    }
    // Without receive times these shapes still read 3.08 to 3.41 MB/s: a return queue that drains by as much as the
    // forward one fills gives the sender the send times, ACK times and round trips of a faster link behind a steady
    // return queue (NET-PATH's Remaining keeps that case).
}

TEST_CASE("BBR: two-way traffic: ACKs ride behind the reverse flow's data, every second packet or after the ACK "
          "delay, a dropped one covered by the next, and an echo server keeps its model at the link",
          "[net][net-path][bbr]")
{
    using crd::net::testing::Link;
    using crd::net::testing::run_flows;
    constexpr u64 relay_rate = 2500000U;
    constexpr u64 relay_one_way = 15U * kMs;
    constexpr u64 relay_buffer = 150000U;
    constexpr u64 ack_bytes = 50U;

    // Every second packet's ACK, the last one's after the 25 ms ACK delay: three packets in two frames.
    {
        Link forward{relay_rate, relay_buffer};
        Link back{relay_rate, relay_buffer};
        Flow sender(CongestionPolicy{}, forward, relay_one_way);
        Flow quiet(CongestionPolicy{}, back, relay_one_way);
        quiet.set_data(0U);
        sender.set_data(3U * kMss);
        sender.set_return_link(back, ack_bytes, nullptr, 2U);
        u64 frames = 0U;
        u64 first_rtt = 0U;
        run_flows({&sender, &quiet}, kSecond,
                  [&]
                  {
                      ++frames;
                      first_rtt = (first_rtt == 0U) ? sender.rtt.latest_ns : first_rtt;
                  });
        CHECK(frames == 2U);
        CHECK(sender.acked_bytes == 3U * kMss);
        CHECK(first_rtt < 2U * relay_one_way + 2U * kMs);
        CHECK(sender.rtt.latest_ns >= 2U * relay_one_way + 25U * kMs);
        CHECK(sender.rtt.latest_ns < 2U * relay_one_way + 28U * kMs);
    }

    // A thin return link (50 KB/s, a 1000-byte buffer) that the ACKs of a 2.5 MB/s flow overrun drops ACKs; the next
    // covers their packets, so every packet is acknowledged or lost as the forward link decided, none for an ACK's
    // sake.
    {
        Link forward{relay_rate, relay_buffer};
        Link back{50000U, 1000U};
        Flow sender(CongestionPolicy{}, forward, relay_one_way);
        Flow quiet(CongestionPolicy{}, back, relay_one_way);
        quiet.set_data(0U);
        sender.set_data(1U << 20U);
        sender.set_return_link(back, ack_bytes);
        u64 widest = 0U; // the most packets one ACK frame acknowledged
        u64 before = 0U;
        run_flows({&sender, &quiet}, 20U * kSecond,
                  [&]
                  {
                      const u64 packets = (sender.acked_bytes - before) / kMss;
                      widest = (packets > widest) ? packets : widest;
                      before = sender.acked_bytes;
                  });
        CAPTURE(sender.acks_dropped, sender.dropped, widest);
        CHECK(sender.acks_dropped > 0U);
        CHECK(widest >= 2U);
        CHECK(sender.lost_bytes == sender.dropped * kMss);
        CHECK(sender.acked_bytes + sender.lost_bytes == sender.sent_bytes);
        CHECK(sender.in_flight == 0U);
    }

    // A return link whose buffer is under one ACK drops every ACK: each packet is acknowledged by the ACK a probe
    // timeout elicits, later than any ACK delay, and none is lost for an ACK's sake.
    {
        Link forward{relay_rate, relay_buffer};
        Link back{relay_rate, ack_bytes - 1U};
        Flow sender(CongestionPolicy{}, forward, relay_one_way);
        Flow quiet(CongestionPolicy{}, back, relay_one_way);
        quiet.set_data(0U);
        sender.set_data(16U * kMss);
        sender.set_return_link(back, ack_bytes);
        run_flows({&sender, &quiet}, 20U * kSecond, [] {});
        CAPTURE(sender.rtt.min_ns, sender.acks_dropped);
        CHECK(sender.acks_dropped == 16U);
        CHECK(sender.acked_bytes == 16U * kMss);
        CHECK(sender.lost_bytes == 0U);
        CHECK(sender.in_flight == 0U);
        CHECK(sender.rtt.min_ns > 2U * relay_one_way + 25U * kMs);
    }

    // The 2.5 MB/s, 30 ms, 150 KB relay row of crd-net-quic-interop-ngtcp2 with BBR as the echo server: a CUBIC
    // client writes 4 MiB, the server writes back what reaches it, and each end's ACKs (every second packet) queue
    // behind the other's data. With and without the client's receive times, the server's model stays at the link, its
    // flight within what the path holds and its drops under 1%.
    for (const bool timestamps : {false, true})
    {
        Link up{relay_rate, relay_buffer};
        Link down{relay_rate, relay_buffer};
        Flow client(CongestionPolicy{}, up, relay_one_way);
        Flow server(bbr_policy(), down, relay_one_way);
        server.set_data(0U);
        server.set_timestamps(timestamps);
        client.set_timestamps(timestamps);
        client.set_data(4U << 20U);
        client.set_return_link(down, ack_bytes, &server, 2U);
        server.set_return_link(up, ack_bytes, nullptr, 2U);
        u64 peak_bw = 0U;
        u64 peak_flight = 0U;
        run_flows({&client, &server}, 20U * kSecond,
                  [&]
                  {
                      const u64 bw = server.ctl->state().bandwidth;
                      peak_bw = (bw > peak_bw) ? bw : peak_bw;
                      peak_flight = (server.in_flight > peak_flight) ? server.in_flight : peak_flight;
                  });
        CAPTURE(timestamps, peak_bw, peak_flight, server.dropped, client.dropped);
        CHECK(server.backlog() == 0U);
        CHECK(server.sent_bytes == client.acked_bytes);
        CHECK(server.acked_bytes + server.lost_bytes == server.sent_bytes);
        CHECK(peak_bw <= relay_rate * 101U / 100U);
        CHECK(peak_flight <= relay_rate * 2U * relay_one_way / kSecond + relay_buffer);
        CHECK(server.dropped * 100U <= server.sent_bytes / kMss);
    }
}

TEST_CASE("BBR: a relay row's recorded upload, replayed, queues the echo server's ACKs and sends them in bursts as "
          "the real row did",
          "[net][net-path][bbr]")
{
    // A failing run of crd-net-quic-interop-ngtcp2's 2.5 MB/s, 30 ms, 150 KB relay row (an ngtcp2 Reno client, Cerid's
    // BBR as the echo server, its sent-packet storage lifted): the client's datagrams as they reached the bottleneck
    // toward the server, which this fixture's link queues and drops again, the ACKs of the server's echo behind them
    // (docs/sessions/2026-12-05-net-path-bbr-recorded-upload.md). The recorded run dropped 27 of them, and 19% to 29%
    // of the real rows' ACKs came within 50 us of the one before.
    using crd::net::testing::Link;
    using crd::net::testing::RecordedSend;
    using crd::net::testing::run_flows;
    static constexpr RecordedSend kRecorded[] =
#include "bbr_relay_upload.inc"
        ;
    u64 recorded_bytes = 0U;
    for (const RecordedSend& send : kRecorded)
    {
        recorded_bytes += send.bytes;
    }
    constexpr u64 relay_rate = 2500000U;
    constexpr u64 relay_one_way = 15U * kMs;
    constexpr u64 relay_buffer = 150000U;
    constexpr u64 ack_bytes = 50U;

    for (const bool timestamps : {false, true})
    {
        Link up{relay_rate, relay_buffer};
        Link down{relay_rate, relay_buffer};
        Flow client(CongestionPolicy{}, up, relay_one_way);
        Flow server(bbr_policy(), down, relay_one_way);
        server.set_data(0U);
        server.set_timestamps(timestamps);
        client.set_timestamps(timestamps);
        client.set_recorded(kRecorded);
        client.set_return_link(down, ack_bytes, &server, 2U);
        server.set_return_link(up, ack_bytes, nullptr, 2U);
        bool startup = true;
        u64 startup_peak = 0U; // the server's largest flight in Startup, against the 225 KB the path holds
        u64 startup_bw = 0U;   // its bandwidth when Startup ended
        u64 frames = 0U;
        u64 bunched = 0U; // the server's ACK frames that came within 50 us of its previous one
        u64 last_ns = 0U;
        u64 acked = 0U;
        u64 done_ns = 0U; // when the last of the echo was acknowledged
        run_flows({&client, &server}, 20U * kSecond,
                  [&]
                  {
                      if (server.acked_bytes == acked)
                      {
                          return;
                      }
                      acked = server.acked_bytes;
                      done_ns = server.now;
                      bunched += (frames != 0U && server.now - last_ns < 50000U) ? 1U : 0U;
                      ++frames;
                      last_ns = server.now;
                      const CongestionState state = server.ctl->state();
                      if (startup && state.phase != CongestionPhase::SlowStart)
                      {
                          startup = false;
                          startup_bw = state.bandwidth;
                      }
                      startup_peak = (startup && server.in_flight > startup_peak) ? server.in_flight : startup_peak;
                  });
        CAPTURE(timestamps, startup_peak, startup_bw, frames, bunched, done_ns, server.dropped, client.dropped);
        CHECK(client.sent_bytes == recorded_bytes);
        CHECK(client.acked_bytes + client.lost_bytes == client.sent_bytes);
        CHECK(client.dropped >= 22U);
        CHECK(client.dropped <= 32U);
        CHECK(bunched * 5U >= frames);
        CHECK(server.backlog() < kMss); // the echo sends whole packets
        CHECK(server.sent_bytes + server.backlog() == client.acked_bytes);
        CHECK(server.acked_bytes + server.lost_bytes == server.sent_bytes);
        CHECK(server.dropped * 100U <= server.sent_bytes / kMss);
        // The rate a fix keeps: Startup ends at the link or above, and the echo is done within 2.1 s.
        CHECK(startup_bw >= relay_rate * 95U / 100U);
        CHECK(done_ns <= 2100U * kMs);
    }
}
