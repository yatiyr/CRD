// crd-net -- congestion control and pacing (NET-PATH; docs/design/network-foundation.md#congestion): the policy's
// bounds and RFC 9002 section 7.2's initial window, slow start and NewReno's avoidance (appendix B) with one reduction
// per recovery period, persistent congestion, no growth while the window was not what held sending back (section 7.8),
// HyStart++ (RFC 9406) into and out of its conservative phase and on to avoidance, CUBIC (RFC 9438) against its curve
// worked in floating point, its Reno-friendly region, fast convergence and idle periods, both controllers' AIMD
// response function on a path that drops datagrams at random, the undo of a period whose every loss proved spurious and
// never of a mark, a live swap carrying the window and the recovery period, a Retry's reset, the window controllers'
// send quantum (a held flight's burst; a restart after idle into a shallow queue on a fast short path loses no more
// than the initial window's burst would) and its train cap (grown from proven trains one probe at a time and never from
// an exact-timer host's short trains or a cold flight's first round, a probe's loss teaching it without a congestion
// event, a fuller queue's loss with one, the cap coming back from an undone period; under coarse host turns no worse
// than the initial window's burst on a shallow queue and filling a deep one's link, beside a version 7 flow too), a
// burst bounded by half a flight that ran out of data, and the pacer's exact credit, burst, debt and release times.

#include "bottleneck_fixture.hpp"

#include <crd/net/congestion.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cmath>

namespace
{
using crd::u32;
using crd::u64;
using crd::usize;
using namespace crd::net;

constexpr u64 kMs = 1000000U;
constexpr u64 kSecond = 1000U * kMs;
constexpr u64 kMss = 1200U;

CongestionPacket packet(u64 number, u64 sent_ns, u64 bytes = kMss, QuicSpace space = QuicSpace::Application)
{
    CongestionPacket out;
    out.bytes = bytes;
    out.number = number;
    out.sent_ns = sent_ns;
    out.space = space;
    return out;
}

QuicRtt rtt_of(u64 latest_ns, u64 smoothed_ns)
{
    QuicRtt rtt;
    rtt.latest_ns = latest_ns;
    rtt.min_ns = latest_ns;
    rtt.smoothed_ns = smoothed_ns;
    return rtt;
}

CongestionPolicy policy_of(CongestionAlgorithm algorithm, bool hystart = false, bool pacing = true)
{
    CongestionPolicy policy;
    policy.algorithm = algorithm;
    policy.hystart = hystart;
    policy.pacing = pacing;
    return policy;
}

// A controller in its own slot, destroyed with it.
struct Controller
{
    CongestionSlot slot;
    DeliveryRateSampler delivery;
    CongestionController* ctl = nullptr;

    explicit Controller(const CongestionPolicy& policy, u64 mss = kMss, const CongestionState* seed = nullptr)
    {
        ctl = make_congestion(policy, mss, seed, slot, delivery, 0U);
        REQUIRE(ctl != nullptr);
    }
    ~Controller() { ctl->~CongestionController(); }
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;

    CongestionController* operator->() const { return ctl; }

    // Sends packets [first, last] at `now`, in flight from `in_flight_before`.
    void send(u64 first, u64 last, u64 now, u64 in_flight_before = 0U) const
    {
        for (u64 n = first; n <= last; ++n)
        {
            ctl->on_sent(packet(n, now), in_flight_before + (n - first + 1U) * kMss, now);
        }
    }

    // One ACK frame acknowledging `number`, sent at `sent_ns`, with an RTT sample.
    void ack(u64 number, u64 sent_ns, u64 now, u64 latest_ns, u64 smoothed_ns = 100U * kMs) const
    {
        ctl->on_acked(packet(number, sent_ns), now);
        ctl->on_ack_end(rtt_of(latest_ns, smoothed_ns), true, 0U, now);
    }
};

// Trains on one controller as a host's turns send them: each train's packets leave at one instant, the bytes before
// each recorded, with over 100 kB in flight (no restart from nothing) and the pacer holding the rest; one ACK frame
// acknowledges every packet outstanding and not lost, ending a round.
struct Trains
{
    static constexpr u64 kKept = 1024U;

    const Controller& c;
    u64 next = 0U;
    u64 acked = 0U;
    u64 now = 0U;
    u64 sent[kKept] = {};
    u64 offset[kKept] = {};
    bool lost[kKept] = {};

    // A train of `bytes` a millisecond on, or with `drained` at once from nothing in flight (the first flight, or a
    // host turn's after its acknowledgements emptied the flight); its first packet's number.
    u64 train(u64 bytes, bool drained = false)
    {
        now += drained ? 0U : kMs;
        const u64 first = next;
        for (u64 before = 0U; before < bytes; before += kMss)
        {
            CongestionPacket out = packet(next, now);
            out.train = before;
            sent[next % kKept] = now;
            offset[next % kKept] = before;
            lost[next % kKept] = false;
            c->on_sent(out, (drained ? 0U : 100000U) + before + kMss, now);
            ++next;
        }
        c->on_limited(CongestionHold::Pacer, now);
        return first;
    }

    [[nodiscard]] u64 sent_ns(u64 number) const { return sent[number % kKept]; }

    void lose(u64 number)
    {
        now += kMs / 10U;
        lost[number % kKept] = true;
        CongestionPacket out = packet(number, sent_ns(number));
        out.train = offset[number % kKept];
        c->on_lost(out, now);
    }

    void ack_all()
    {
        now += kMs;
        for (; acked < next; ++acked)
        {
            if (!lost[acked % kKept])
            {
                c->on_acked(packet(acked, sent_ns(acked)), now);
            }
        }
        c->on_ack_end(rtt_of(kMs, kMs), true, 100000U, now);
    }

    void round(u64 bytes, bool drained = false)
    {
        static_cast<void>(train(bytes, drained));
        ack_all();
    }
};

} // namespace

TEST_CASE("congestion: policies out of range are refused and the initial window follows RFC 9002 section 7.2",
          "[net][net-path][congestion]")
{
    CHECK(congestion_policy_valid(CongestionPolicy{}));
    const auto refused = [](auto change)
    {
        CongestionPolicy policy;
        change(policy);
        CongestionSlot slot;
        DeliveryRateSampler delivery;
        CHECK_FALSE(congestion_policy_valid(policy));
        CHECK(make_congestion(policy, kMss, nullptr, slot, delivery, 0U) == nullptr);
    };
    refused([](CongestionPolicy& p) { p.version = kCongestionInterfaceVersion + 1U; });
    refused([](CongestionPolicy& p) { p.algorithm = static_cast<CongestionAlgorithm>(7U); });
    refused([](CongestionPolicy& p) { p.minimum_packets = 1U; });
    refused([](CongestionPolicy& p) { p.initial_packets = 1U; });
    refused([](CongestionPolicy& p) { p.initial_packets = kCongestionMaxInitialPackets + 1U; });
    refused([](CongestionPolicy& p) { p.pacing_gain = kCongestionMinPacingGain - 1U; });
    refused([](CongestionPolicy& p) { p.pacing_gain = kCongestionMaxPacingGain + 1U; });
    CongestionSlot slot;
    DeliveryRateSampler delivery;
    CHECK(make_congestion(CongestionPolicy{}, kMss - 1U, nullptr, slot, delivery, 0U) == nullptr);
    CHECK(make_congestion(CongestionPolicy{}, 65536U, nullptr, slot, delivery, 0U) == nullptr);

    // min(10 * mss, max(14720, 2 * mss)), and the same per packet for other counts.
    CHECK(Controller(CongestionPolicy{})->window() == 12000U);
    CHECK(Controller(CongestionPolicy{}, 1500U)->window() == 14720U);
    CongestionPolicy two;
    two.initial_packets = 2U;
    CHECK(Controller(two)->window() == 2400U);
    CongestionPolicy many;
    many.initial_packets = 32U;
    CHECK(Controller(many)->window() == 38400U);
    const Controller fresh(CongestionPolicy{});
    CHECK(fresh->algorithm() == CongestionAlgorithm::Cubic);
    CHECK(fresh->burst(QuicRtt{}) == 12000U);
    CHECK(fresh->state().phase == CongestionPhase::SlowStart);
    CHECK(fresh->state().slow_start_threshold == kCongestionMaxWindow);
    CHECK(fresh->state().recovery_start_ns == kNeverNs);
}

TEST_CASE("congestion: a new datagram size resizes the initial and minimum windows, and an initial window follows it",
          "[net][net-path][congestion][quic-pmtu]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        // Still at its initial window: it takes the new size's (RFC 9002 section 7.2).
        const Controller fresh(policy_of(algorithm));
        REQUIRE(fresh->window() == 12000U);
        fresh->set_max_datagram(1472U);
        CHECK(fresh->window() == 14720U);
        CHECK(fresh->burst(QuicRtt{}) == 14720U);
        fresh->set_max_datagram(9000U);
        CHECK(fresh->window() == 18000U); // min(10 * 9000, max(14720, 2 * 9000))
        fresh->set_max_datagram(1U);      // below QUIC's floor: the floor
        CHECK(fresh->window() == 12000U);

        // A window that grew keeps its bytes; the minimum follows the size, also after persistent congestion.
        const Controller grown(policy_of(algorithm));
        grown.send(0U, 9U, 0U);
        for (u64 n = 0U; n <= 9U; ++n)
        {
            grown.ack(n, 0U, 100U * kMs, 100U * kMs);
        }
        const u64 window = grown->window();
        REQUIRE(window > 12000U);
        grown->set_max_datagram(1472U);
        CHECK(grown->window() == window);
        grown->on_persistent_congestion(200U * kMs);
        CHECK(grown->window() == 2U * 1472U);
        grown->set_max_datagram(kMss); // a black hole: back to the floor
        CHECK(grown->window() == 2U * 1472U);
        grown->on_persistent_congestion(300U * kMs);
        CHECK(grown->window() == 2U * kMss);
        // A grown size raises a window below the new minimum to it, and the threshold with it.
        grown->set_max_datagram(9000U);
        CHECK(grown->window() == 2U * 9000U);
        CHECK(grown->state().slow_start_threshold >= 2U * 9000U);
    }
}

TEST_CASE("congestion: the pacing rate is the gain times the window per smoothed RTT", "[net][net-path][congestion]")
{
    const Controller reno(policy_of(CongestionAlgorithm::NewReno));
    CHECK(reno->pacing_rate(rtt_of(100U * kMs, 100U * kMs)) == 150000U); // 1.25 * 12000 bytes / 0.1 s
    CHECK(reno->pacing_rate(rtt_of(0U, 0U)) == 0U);                       // no time to spread over: unpaced
    CongestionPolicy doubled = policy_of(CongestionAlgorithm::NewReno);
    doubled.pacing_gain = 200U;
    CHECK(Controller(doubled)->pacing_rate(rtt_of(kMs, 10U * kMs)) == 2400000U);
    CHECK(Controller(policy_of(CongestionAlgorithm::NewReno, false, false))->pacing_rate(rtt_of(kMs, kMs)) == 0U);
    // The largest window at the largest gain over 1 ns does not wrap.
    CongestionState huge;
    huge.window = kCongestionMaxWindow;
    CongestionPolicy fastest = policy_of(CongestionAlgorithm::Cubic);
    fastest.pacing_gain = kCongestionMaxPacingGain;
    const Controller big(fastest, kMss, &huge);
    CHECK(big->window() == kCongestionMaxWindow);
    CHECK(big->pacing_rate(rtt_of(1U, 1U)) == kCongestionMaxWindow * 4U * 1000000000U);
}

TEST_CASE("congestion: pace() is the pacing rate, burst and release quantum of one RTT, for every controller",
          "[net][net-path][congestion]")
{
    constexpr CongestionAlgorithm algorithms[] = {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic,
                                                  CongestionAlgorithm::Bbr,     CongestionAlgorithm::Prague,
                                                  CongestionAlgorithm::Scream,  CongestionAlgorithm::Gcc};
    constexpr u64 smoothed_rtts[] = {0U, kMs / 4U, kMs, 20U * kMs, 250U * kMs};
    for (const CongestionAlgorithm algorithm : algorithms)
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const CongestionPolicy policy = policy_of(algorithm);
        const Controller c(policy);
        Trains trains{c};
        bool held = false; // a burst past the initial window, which a held flight's quantum gives
        // Growing trains, a loss in one (a proven train length: a release quantum) and the rounds after it.
        for (u64 step = 0U; step < 40U; ++step)
        {
            if (step == 12U)
            {
                trains.lose(trains.train(24U * kMss) + 20U);
                trains.ack_all();
            }
            else
            {
                trains.round(((step < 32U) ? step + 1U : 32U) * kMss);
            }
            for (const u64 smoothed : smoothed_rtts)
            {
                const QuicRtt rtt = rtt_of(smoothed, smoothed);
                const CongestionPace pace = c->pace(rtt);
                CHECK(pace.rate == c->pacing_rate(rtt));
                CHECK(pace.burst == c->burst(rtt));
                CHECK(pace.quantum == c->release_quantum(rtt));
                held = held || pace.burst > congestion_initial_window(policy, kMss);
            }
        }
        if (algorithm == CongestionAlgorithm::NewReno || algorithm == CongestionAlgorithm::Cubic)
        {
            CHECK(held);
        }
    }
}

TEST_CASE("congestion: a held flight's burst is a millisecond of its pacing rate, from the initial window to the train "
          "cap, and a restarted or application-limited one bursts the initial window",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        // A grown window whose flight the window or the pacer held back, on a path whose longest trains went
        // clean (the train cap): 1.25 * 400000 bytes / 10 ms is 50 MB a second, 50000 bytes a millisecond. Without
        // that cap, what no train has proven, the burst is the initial window.
        CongestionState grown;
        grown.window = 400000U;
        grown.limited = true;
        CHECK(Controller(policy_of(algorithm), kMss, &grown)->burst(rtt_of(10U * kMs, 10U * kMs)) == 12000U);
        grown.train_cap = 65536U; // a saved cap past one train is held to it
        constexpr u64 train = 54U * kMss;
        const Controller fast(policy_of(algorithm), kMss, &grown);
        CHECK(fast->burst(rtt_of(10U * kMs, 10U * kMs)) == 50000U);
        CHECK(fast->burst(rtt_of(20U * kMs, 20U * kMs)) == 25000U);
        // Faster still: one train at most, the 54 datagrams of 1200 bytes an IPv4 UDP payload carries. A slow or long
        // path: the initial window (RFC 9002 section 7.7), as with no round trip or no pacing.
        CHECK(fast->burst(rtt_of(kMs, kMs)) == train);
        CHECK(fast->burst(rtt_of(1U, 1U)) == train);
        CHECK(fast->burst(rtt_of(10U * kSecond, 10U * kSecond)) == 12000U);
        CHECK(fast->burst(rtt_of(0U, 0U)) == 12000U);
        const Controller unpaced(policy_of(algorithm, false, false), kMss, &grown);
        CHECK(unpaced->burst(rtt_of(kMs, kMs)) == 12000U);
        // A policy of version 7, before the quantum: the initial window.
        CongestionPolicy seven = policy_of(algorithm);
        seven.version = 7U;
        CHECK(Controller(seven, kMss, &grown)->burst(rtt_of(kMs, kMs)) == 12000U);

        // A flight that starts from nothing in flight bursts the initial window until the pacer holds it back; one
        // that finds packets in flight keeps the quantum.
        fast.send(0U, 0U, kMs);
        CHECK(fast->burst(rtt_of(kMs, kMs)) == 12000U);
        fast.send(1U, 4U, kMs, kMss);
        CHECK(fast->burst(rtt_of(kMs, kMs)) == 12000U);
        fast->on_limited(CongestionHold::Pacer, kMs);
        CHECK(fast->burst(rtt_of(kMs, kMs)) == train);
        fast.send(5U, 5U, kMs, 5U * kMss);
        CHECK(fast->burst(rtt_of(kMs, kMs)) == train);
        // So does a flight the window itself holds: its next packet would not fit.
        fast.send(6U, 6U, 2U * kMs);
        REQUIRE(fast->burst(rtt_of(kMs, kMs)) == 12000U);
        fast.send(7U, 7U, 2U * kMs, fast->window() - kMss);
        CHECK(fast->burst(rtt_of(kMs, kMs)) == train);

        // Nothing held back this round or the last (an application-limited sender): the initial window.
        const Controller limited(policy_of(algorithm), kMss, &grown);
        grown.limited = false;
        const Controller idle(policy_of(algorithm), kMss, &grown);
        CHECK(limited->burst(rtt_of(kMs, kMs)) == train);
        CHECK(idle->burst(rtt_of(kMs, kMs)) == 12000U);

        // An initial window past the cap (datagrams of 65000 bytes, two of them) is still the floor.
        const Controller jumbo(policy_of(algorithm), 65000U);
        REQUIRE(jumbo->window() == 130000U);
        jumbo->on_limited(CongestionHold::Pacer, 0U);
        CHECK(jumbo->burst(rtt_of(kMs, kMs)) == 130000U);
    }
}

TEST_CASE("congestion: from version 15 a host turning every send quantum or longer bursts its turn's whole datagrams "
          "though they are under a train, where version 14 burst a millisecond of the rate",
          "[net][net-path][congestion]")
{
    // A held flight's pacing rate is 1.25 * 200000 bytes / 100 ms, 2.5 MB a second: a 60 Hz turn carries 34 whole
    // datagrams (40,800 bytes), under one train. Version 14 burst a millisecond of the rate there, floored at the
    // initial window, so a host served once a frame sent 10 datagrams a turn where its window paced more (2026-12-06).
    constexpr u64 train = 54U * kMss;
    struct Turn
    {
        u64 ns;
        u64 fifteen; // the burst from version 15
        u64 fourteen;
    };
    const Turn turns[] = {{16666667U, 34U * kMss, 12000U}, // a 60 Hz frame
                          {10U * kMs, 20U * kMss, 12000U}, // 25,000 bytes: 20 datagrams
                          {4U * kMs, 12000U, 12000U},      // 8 datagrams: the initial window is the floor
                          {kMs, 12000U, 12000U},           // a quantum: a millisecond either way
                          {500000U, 12000U, 12000U},       // a finer host: a millisecond of the rate
                          {50U * kMs, train, train}};      // past a train: the train cap, either version
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const Turn& turn : turns)
        {
            INFO("algorithm " << static_cast<int>(algorithm) << " turn " << turn.ns);
            CongestionState host;
            host.window = 200000U;
            host.limited = true;
            host.train_cap = train;
            host.host_turn_ns = turn.ns;
            CongestionPolicy fourteen = policy_of(algorithm);
            fourteen.version = 14U;
            const Controller now(policy_of(algorithm), kMss, &host);
            const Controller before(fourteen, kMss, &host);
            REQUIRE(now->state().host_turn_ns == turn.ns);
            REQUIRE(now->pacing_rate(rtt_of(100U * kMs, 100U * kMs)) == 2500000U);
            CHECK(now->burst(rtt_of(100U * kMs, 100U * kMs)) == turn.fifteen);
            CHECK(before->burst(rtt_of(100U * kMs, 100U * kMs)) == turn.fourteen);
        }
    }
}

TEST_CASE("congestion: a send quantum is at most the whole datagrams one host train carries, at every datagram size, "
          "for the window controllers and BBR",
          "[net][net-path][congestion]")
{
    // A window whose rate's millisecond passes any train (5 GB a second at a 1 ms round trip), seeded with the
    // largest cap, so the train alone sizes the burst: an IPv4 UDP payload's whole datagrams, one at least.
    struct Size
    {
        u64 datagram;
        u64 train;
    };
    const Size sizes[] = {
        {1472U, 44U * 1472U}, {1200U, 54U * 1200U}, {1280U, 51U * 1280U}, {9000U, 7U * 9000U}, {30000U, 2U * 30000U}};
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CongestionState grown;
        grown.window = 4000000U;
        grown.limited = true;
        grown.train_cap = 65536U;
        for (const Size& size : sizes)
        {
            INFO("datagram " << size.datagram);
            const Controller c(policy_of(algorithm), size.datagram, &grown);
            CHECK(c->state().train_cap == size.train);
            CHECK(c->burst(rtt_of(kMs, kMs)) == size.train);
            // Proven past the initial window: the pacer's release quantum (version 9).
            const u64 initial = congestion_initial_window(policy_of(algorithm), size.datagram);
            CHECK(c->release_quantum(rtt_of(kMs, kMs)) == size.train - initial);
        }
        // A full pacer at that burst releases one train at an instant: 44 datagrams of 1472 bytes, where 64 KiB of
        // credit released a 45th the host sends alone.
        const Controller ethernet(policy_of(algorithm), 1472U, &grown);
        const u64 burst = ethernet->burst(rtt_of(kMs, kMs));
        const u64 rate = ethernet->pacing_rate(rtt_of(kMs, kMs));
        Pacer pacer;
        u32 released = 0U;
        while (pacer.release_ns(kSecond, rate, burst, ethernet->release_quantum(rtt_of(kMs, kMs))) == kSecond)
        {
            pacer.on_sent(1472U, kSecond, rate, burst);
            ++released;
        }
        CHECK(released == 44U);
        // A path whose datagram grows (the PMTU search): the cap learned at 1200 bytes holds no 45th 1472-byte one.
        const Controller resized(policy_of(algorithm), kMss, &grown);
        REQUIRE(resized->burst(rtt_of(kMs, kMs)) == 54U * kMss);
        resized->set_max_datagram(1472U);
        CHECK(resized->burst(rtt_of(kMs, kMs)) == 44U * 1472U);
        resized->set_max_datagram(kMss);
        CHECK(resized->burst(rtt_of(kMs, kMs)) == 54U * kMss);
    }
    // BBR's quantum, from its first: at least two datagrams and the initial window, at most one train, here one
    // 40000-byte datagram, where 64 KiB held a datagram and a part of the next.
    CHECK(Controller(policy_of(CongestionAlgorithm::Bbr), 40000U)->burst(rtt_of(kMs, kMs)) == 40000U);
    CHECK(Controller(policy_of(CongestionAlgorithm::Bbr), kMss)->burst(rtt_of(kMs, kMs)) == 10U * kMss);
}

TEST_CASE("congestion: a burst past the initial window is at most half a flight that ran out of data, never below that "
          "window",
          "[net][net-path][congestion]")
{
    // No flight known (the largest count): the burst as it is, as for any burst within the initial window.
    CHECK(congestion_flight_burst(65536U, 12000U, ~u64{0}) == 65536U);
    CHECK(congestion_flight_burst(12000U, 12000U, 0U) == 12000U);
    CHECK(congestion_flight_burst(9000U, 12000U, 0U) == 9000U); // a smaller burst (Prague's 250 us) is never raised
    // A 64 KiB flight: two trains of 32 KiB; one of 200000 bytes keeps the whole 64 KiB burst, as does one of 131072.
    CHECK(congestion_flight_burst(65536U, 12000U, 65536U) == 32768U);
    CHECK(congestion_flight_burst(65536U, 12000U, 65537U) == 32768U);
    CHECK(congestion_flight_burst(65536U, 12000U, 131071U) == 65535U);
    CHECK(congestion_flight_burst(65536U, 12000U, 131072U) == 65536U);
    CHECK(congestion_flight_burst(65536U, 12000U, 200000U) == 65536U);
    // A flight under two initial windows (an application's small writes, a restart from nothing): the initial window.
    CHECK(congestion_flight_burst(65536U, 12000U, 24001U) == 12000U);
    CHECK(congestion_flight_burst(65536U, 12000U, 23999U) == 12000U);
    CHECK(congestion_flight_burst(65536U, 12000U, 0U) == 12000U);
    CHECK(congestion_flight_burst(12001U, 12000U, 0U) == 12000U);
    // The largest counts do not wrap.
    CHECK(congestion_flight_burst(~u64{0}, 12000U, ~u64{0} - 1U) == ~u64{0} / 2U);
    static_assert(congestion_flight_burst(65536U, 14720U, 40000U) == 20000U);
}

TEST_CASE("congestion: the train cap grows from proven trains by one probe train at a time, and only a probe's loss "
          "teaches it without a congestion event",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        // A window whose rate's millisecond passes 64 KiB (500 MB a second at a 1 ms round trip), so the cap alone
        // sizes the burst.
        CongestionState grown;
        grown.window = 400000U;
        grown.limited = true;
        const Controller c(policy_of(algorithm), kMss, &grown);
        Trains s{c};
        const QuicRtt rtt = rtt_of(kMs, kMs);
        CHECK(c->state().train_cap == 12000U);
        CHECK(c->burst(rtt) == 12000U);

        // Trains that reached the proven initial window, judged clean by the round after: the cap doubles.
        s.round(12000U);
        s.round(12000U);
        CHECK(c->state().train_cap == 24000U);
        CHECK(c->burst(rtt) == 24000U);
        // The probe is one train past the proven 12000 bytes; the trains after it keep to them until the round
        // after the probe's proves it. Then a round sends every train at that length, judged by the next.
        s.train(24000U);
        s.train(12000U);
        CHECK(c->burst(rtt) == 12000U);
        s.ack_all();
        s.round(12000U);
        CHECK(c->state().train_cap == 24000U);
        CHECK(c->burst(rtt) == 24000U);
        s.round(24000U);
        CHECK(c->state().train_cap == 24000U);
        s.round(24000U);
        CHECK(c->state().train_cap == 48000U);

        // A probe that loses a packet past the proven 24000 bytes: no congestion event, and the cap is the bytes
        // before it, a datagram's growth away once kTrainHoldRounds rounds have gone clean at it.
        u64 window = c->window();
        u64 first = s.train(48000U);
        s.lose(first + 30U);
        CHECK(c->state().reductions == 0U);
        CHECK(c->window() == window);
        CHECK(c->state().train_cap == 36000U);
        s.ack_all();
        for (u32 round = 0U; round < 9U; ++round)
        {
            CHECK(c->state().train_cap == 36000U);
            s.round(36000U);
        }
        CHECK(c->state().train_cap == 37200U);
        // That growth loses at once: a probe again, and the next waits twice as long.
        first = s.train(37200U);
        s.lose(first + 30U);
        CHECK(c->state().reductions == 0U);
        CHECK(c->state().train_cap == 36000U);
        s.ack_all();
        for (u32 round = 0U; round < 17U; ++round)
        {
            CHECK(c->state().train_cap == 36000U);
            s.round(36000U);
        }
        CHECK(c->state().train_cap == 37200U);

        // A probe proven deep enough whose drain fails: a loss past the initial window of a train its drain round
        // sent, and another of that period found after it, start no congestion event; the cap is the length before.
        s.train(37200U);
        s.train(36000U);
        s.ack_all();
        s.round(36000U);
        REQUIRE(c->burst(rtt) == 37200U);
        first = s.train(37200U);
        const u64 second = s.train(37200U);
        window = c->window();
        s.lose(second + 16U);
        s.lose(first + 12U);
        CHECK(c->state().reductions == 0U);
        CHECK(c->window() == window);
        CHECK(c->state().train_cap == 36000U);
        s.ack_all();

        // A loss past the initial window's bytes of a train within the proven length, outside any probe: the queue
        // is fuller than it was, a congestion event, the cap the bytes before it; it doubles back to the length
        // proven before once a round proves it.
        first = s.train(36000U);
        s.lose(first + 11U);
        CHECK(c->state().reductions == 1U);
        CHECK(c->state().train_cap == 13200U);
        CHECK(c->state().phase == CongestionPhase::Recovery);
        CHECK(c->burst(rtt) == 13200U); // a recovery period bursts the proven length
        s.ack_all();
        s.round(13200U);
        s.round(13200U);
        CHECK(c->state().train_cap == 26400U);
        for (u32 round = 0U; round < 4U; ++round)
        {
            s.round(26400U); // the probe, the round that proves it, its drain and the round that judges it
        }
        CHECK(c->state().train_cap == 36000U);
        // A loss within the initial window's bytes teaches nothing and is the congestion event it always was.
        first = s.train(36000U);
        s.lose(first + 5U);
        CHECK(c->state().reductions == 2U);
        CHECK(c->state().train_cap == 36000U);

        // A seed carries the cap from another window controller, and a reset forgets it.
        CongestionState taught = grown;
        taught.train_cap = 30000U;
        const Controller seeded(policy_of(algorithm), kMss, &taught);
        CHECK(seeded->state().train_cap == 30000U);
        CHECK(seeded->burst(rtt) == 30000U);
        seeded->reset(0U);
        CHECK(seeded->state().train_cap == 12000U);

        // A recovery period bursts the proven 24000 bytes: not the 48000 of a growth whose probe has not gone, and
        // not the initial window. The period over, the cap again.
        const Controller held(policy_of(algorithm), kMss, &grown);
        Trains h{held};
        h.round(12000U);
        h.round(12000U);
        h.train(24000U);
        h.train(12000U);
        h.ack_all();
        h.round(12000U);
        h.round(24000U);
        h.round(24000U);
        REQUIRE(held->state().train_cap == 48000U);
        REQUIRE(held->burst(rtt) == 48000U);
        h.lose(h.train(12000U) + 2U);
        REQUIRE(held->state().phase == CongestionPhase::Recovery);
        CHECK(held->burst(rtt) == 24000U);
        h.ack_all();
        CHECK(held->burst(rtt) == 24000U); // only packets sent before the reduction acknowledged
        h.round(12000U);
        CHECK(held->state().phase != CongestionPhase::Recovery);
        CHECK(held->burst(rtt) == 48000U);

        // Before version 8 no train cap is kept: the burst is the initial window, and every loss reduces.
        CongestionPolicy seven = policy_of(algorithm);
        seven.version = 7U;
        const Controller old(seven, kMss, &grown);
        Trains t{old};
        t.round(12000U);
        t.round(12000U);
        CHECK(old->state().train_cap == 0U);
        first = t.train(24000U);
        t.lose(first + 15U);
        CHECK(old->state().reductions == 1U);
        CHECK(old->burst(rtt) == 12000U);
    }
}

TEST_CASE("congestion: a period whose train loss proved spurious gives the train cap back",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        CongestionState grown;
        grown.window = 400000U;
        grown.limited = true;
        grown.train_cap = 36000U;
        const Controller c(policy_of(algorithm), kMss, &grown);
        Trains s{c};
        const u64 first = s.train(36000U);
        s.lose(first + 20U);
        REQUIRE(c->state().reductions == 1U);
        REQUIRE(c->state().train_cap == 24000U);
        CongestionPacket late = packet(first + 20U, s.sent_ns(first + 20U));
        late.train = 24000U;
        c->on_spurious(late, s.now, s.now + kMs);
        CHECK(c->state().undone == 1U);
        CHECK(c->state().train_cap == 36000U);
        CHECK(c->burst(rtt_of(kMs, kMs)) == 36000U);
    }
}

// The jittered 60 Hz host's collapse over 128 MiB (2026-12-05): a reduction's loss at a short train offset drops the
// cap there, the cap doubles back to the length proven before as a probe with its drain, and a second short loss in
// that drain is taken as the probe's: no congestion event, the cap the length before the last doubling, and the
// ceiling gone, so the cap regrows a datagram a wait from there (129,536 bytes a 16.7 ms frame where the link drains
// 208,533).
TEST_CASE("congestion: a short loss in the drain of a train cap's return to its ceiling is the probe's answer, which "
          "forgets the ceiling",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CongestionState grown;
        grown.window = 400000U;
        grown.limited = true;
        grown.train_cap = 36000U;
        const Controller c(policy_of(algorithm), kMss, &grown);
        Trains s{c};
        const QuicRtt rtt = rtt_of(kMs, kMs);
        // A loss past the initial window of a train within the proven length: a congestion event, the cap the bytes
        // before it and the ceiling the 36000 proven bytes; the cap doubles back to it once each length is proven.
        u64 first = s.train(36000U);
        s.lose(first + 11U);
        REQUIRE(c->state().reductions == 1U);
        REQUIRE(c->state().train_cap == 13200U);
        s.ack_all();
        s.round(13200U);
        s.round(13200U);
        REQUIRE(c->state().train_cap == 26400U);
        for (u32 round = 0U; round < 4U; ++round)
        {
            s.round(26400U);
        }
        REQUIRE(c->state().train_cap == 36000U);
        // The return to 36000 bytes is a probe: one train at it, the round that proves it, then its drain round.
        s.train(36000U);
        s.train(26400U);
        CHECK(c->burst(rtt) == 26400U);
        s.ack_all();
        s.round(26400U);
        REQUIRE(c->burst(rtt) == 36000U);
        // A loss in the drain round at 13,200 bytes, short of the 26400 bytes proven before the doubling: the probe's
        // answer, so no congestion event and the cap the length before.
        const u64 window = c->window();
        first = s.train(36000U);
        s.lose(first + 11U);
        CHECK(c->state().reductions == 1U);
        CHECK(c->window() == window);
        CHECK(c->state().train_cap == 26400U);
        s.ack_all();
        // The ceiling is gone: the cap waits twice the hold and then grows a datagram, not back to 36000 bytes.
        for (u32 round = 0U; round < 17U; ++round)
        {
            CHECK(c->state().train_cap == 26400U);
            s.round(26400U);
        }
        CHECK(c->state().train_cap == 27600U);
    }
}

// A full queue's tail drop loses the rest of a train with its first lost packet. The next of those losses, at or past
// the cap the first lowered, is taken as a probe's: the ceiling goes, so the cap regrows a datagram a wait and a
// spurious drop's undo cannot give it back (2026-12-05: 13 of the 14 ceilings set over the executor case's transfers
// went at the next loss of the same train). Covering those losses by the first's lesson kept the ceiling and moved the
// jittered 60 Hz host's 128 MiB from 9.96 to 12.04 MB/s, but the returns to it cost drops (8,836 more over the
// 600-row grid, CUBIC at 60 Hz and 100 us 87.2% to 81.4% of the link over 60 s), so this answer stands.
TEST_CASE("congestion: the rest of a train a short loss's tail drop lost is a probe's answer, which forgets the "
          "ceiling, also for a spurious drop's undo",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CongestionState grown;
        grown.window = 400000U;
        grown.limited = true;
        grown.train_cap = 36000U;
        {
            // A loss at 13,200 bytes, the three datagrams after it and a later train's at 24,000, all sent before
            // the lesson: one congestion event, the cap the bytes before the first.
            const Controller c(policy_of(algorithm), kMss, &grown);
            Trains s{c};
            const u64 first = s.train(36000U);
            const u64 later = s.train(36000U);
            for (const u64 number : {first + 11U, first + 12U, first + 13U, first + 14U, later + 20U})
            {
                s.lose(number);
            }
            CHECK(c->state().reductions == 1U);
            CHECK(c->state().train_cap == 13200U);
            s.ack_all();
            // No ceiling: where a single loss's cap doubles back to 36000 bytes in two rounds, this one waits the
            // hold and grows a datagram.
            for (u32 round = 0U; round < 9U; ++round)
            {
                CHECK(c->state().train_cap == 13200U);
                s.round(13200U);
            }
            CHECK(c->state().train_cap == 14400U);
        }
        {
            // Every loss of that period acknowledged after all undoes the reduction, but the cap stays lowered.
            const Controller c(policy_of(algorithm), kMss, &grown);
            Trains s{c};
            const u64 first = s.train(36000U);
            const u64 lost_ns = s.now + kMs / 10U;
            for (const u64 number : {first + 20U, first + 21U, first + 22U})
            {
                s.lose(number);
            }
            REQUIRE(c->state().reductions == 1U);
            REQUIRE(c->state().train_cap == 24000U);
            for (const u64 number : {first + 20U, first + 21U, first + 22U})
            {
                CongestionPacket late = packet(number, s.sent_ns(number));
                late.train = (number - first) * kMss;
                c->on_spurious(late, lost_ns, s.now + kMs);
            }
            CHECK(c->state().undone == 1U);
            CHECK(c->state().train_cap == 24000U);
        }
    }
}

TEST_CASE("congestion: neither a cold flight's first round (the first, or one after idle) nor trains short of the "
          "proven length grow the train cap, so an exact-timer host keeps the initial window's burst",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        // From nothing in flight the initial window leaves in one train, then ACK-clocked trains of two datagrams
        // (an exact-timer host's): the cap stays the initial window, as does what a live swap carries.
        const Controller c(policy_of(algorithm));
        const QuicRtt rtt = rtt_of(kMs, kMs);
        Trains s{c};
        s.round(12000U, true);
        for (u32 round = 0U; round < 8U; ++round)
        {
            s.round(2U * kMss);
            CHECK(c->state().train_cap == 12000U);
            CHECK(c->burst(rtt) == 12000U);
        }
        const CongestionState held = c->state();
        const Controller swapped(policy_of(algorithm), kMss, &held);
        CHECK(swapped->burst(rtt) == 12000U);
        // A flight restarted after idle (2 ms after the last acknowledgement) proves nothing either.
        s.now += 2U * kMs;
        s.round(12000U, true);
        CHECK(c->state().train_cap == 12000U);
        // A train that reaches the proven length, as a coarse host's turn sends it 100 us after the acknowledgements
        // that emptied the flight (the turn reads its clock again to send): the cap doubles at that round's end.
        s.now += kMs / 10U;
        s.round(12000U, true);
        CHECK(c->state().train_cap == 24000U);
        CHECK(c->burst(rtt) == 24000U);
    }
    // On a 1 Gbit/s, 2 ms path with a 12 KB queue and exact timers, the unproven 24000 bytes of pacer credit sent
    // ACK-clocked runs of twice the link's rate in slow start and overflowed the queue at a 61,200-byte window: slow
    // start ended at 114,000 bytes, and over 10 s CUBIC got 87.4% of the link against version 7's 88.3%. Now version
    // 8 sends what version 7 sends there.
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CongestionPolicy seven = policy_of(algorithm, true);
        seven.version = 7U;
        crd::net::testing::Flow old(seven, 125000000U, kMs, 12000U);
        crd::net::testing::Flow now(policy_of(algorithm, true), 125000000U, kMs, 12000U);
        old.run(kSecond);
        now.run(kSecond);
        CHECK(now.acked_bytes >= old.acked_bytes);
        CHECK(now.ctl->state().train_cap == 12000U);
    }
}

TEST_CASE("congestion: restarts after idle on a fast short path into a shallow queue burst the initial window and pace "
          "their first round at one window per smoothed RTT",
          "[net][net-path][congestion]")
{
    // 1 Gbit/s, a 2 ms round trip and a 32 KiB drop-tail queue, version 8 from the first byte: 8 MiB, then twenty
    // times a MiB a second apart. A whole quantum (64 KiB) out of a full pacer at each restart overflowed the queue
    // every time (114 to 157 drops, 17 to 20 reductions). With the initial window's burst, a restart's first round at
    // the pacing gain still put a fifth of the window the slow start left (NewReno 277,781 bytes, the path's
    // bandwidth-delay product and its queue) into the queue: 32 drops and 2 reductions, and a version 7 restart from
    // that window the same. Paced at one window per smoothed RTT, the round its ACK clock last ran at: NewReno 1 drop
    // and 1 reduction, CUBIC none, and each MiB delivered 12.4 and 11.5 ms after its write (14.4 and 12.9 before).
    // Since slow start keeps the initial window's burst on these exact timers (the train cap grows from no train), it
    // leaves version 7's windows (NewReno 184,990 bytes, CUBIC 203,201): 1 and 0 drops, 11.5 and 11.1 ms.
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        crd::net::testing::Flow path(policy_of(algorithm, true), 125000000U, kMs, 32768U);
        path.set_data(8U << 20U);
        path.run(2U * kSecond);
        const u64 dropped = path.dropped;
        const u64 reductions = path.ctl->state().reductions;
        for (u64 cycle = 1U; cycle <= 20U; ++cycle)
        {
            path.add_data(1U << 20U);
            path.run((2U + cycle) * kSecond);
        }
        CHECK(path.acked_bytes + path.lost_bytes == path.sent_bytes); // all written, less a datagram's remainder
        CHECK(path.sent_bytes + kMss > (28U << 20U));
        CHECK(path.dropped - dropped <= 2U);
        CHECK(path.ctl->state().reductions - reductions <= (algorithm == CongestionAlgorithm::NewReno ? 1U : 0U));
    }
}

TEST_CASE("congestion: a flight restarted from nothing in flight paces at one window per smoothed RTT until its first "
          "acknowledgement",
          "[net][net-path][congestion]")
{
    const QuicRtt rtt = rtt_of(10U * kMs, 10U * kMs);
    CongestionState grown;
    grown.window = 100U * kMss;
    grown.slow_start_threshold = 50U * kMss;
    grown.limited = true;
    for (const u32 version : {7U, 8U})
    {
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
        {
            INFO("version " << version << " algorithm " << static_cast<int>(algorithm));
            CongestionPolicy policy = policy_of(algorithm);
            policy.version = version;
            const Controller c(policy, kMss, &grown);
            const auto at = [&](u64 gain)
            {
                return c->window() * gain * (kNanosPerSecond / 100U) / rtt.smoothed_ns;
            };
            const u64 restarted = (version >= 8U) ? 100U : 125U;
            CHECK(c->pacing_rate(rtt) == at(125U)); // nothing sent yet: no flight restarted
            c.send(0U, 9U, 0U);                     // from nothing in flight
            CHECK(c->pacing_rate(rtt) == at(restarted));
            // The pacer holding it back ends the restart's burst, not its round.
            c->on_limited(CongestionHold::Pacer, 0U);
            CHECK(c->pacing_rate(rtt) == at(restarted));
            c.ack(0U, 0U, 10U * kMs, 10U * kMs, 10U * kMs); // its first acknowledgement: the ACK clock runs again
            CHECK(c->pacing_rate(rtt) == at(125U));
            c.send(10U, 19U, 10U * kMs, 9U * kMss); // a send with packets in flight restarts nothing
            CHECK(c->pacing_rate(rtt) == at(125U));
            c.send(20U, 20U, 20U * kMs); // in flight drained to nothing: a restart again
            CHECK(c->pacing_rate(rtt) == at(restarted));
            c.ack(20U, 20U * kMs, 30U * kMs, 10U * kMs, 10U * kMs);
            CHECK(c->pacing_rate(rtt) == at(125U));
        }
    }
    // A flight the pacer held whose acknowledgements emptied it did not idle, on any host's turn: a game polling once
    // a frame sent the initial window a frame, and a host turning every 500 us over a 100 us path, each turn reading
    // the whole flight's acknowledgements, was held to 19% of 1 Gbit/s where it fills the link (a restart on a host
    // measured finer than a millisecond, tried for the loopback board's wall rate, did that).
    for (const u64 turn : {u64{0U}, u64{20000U}, u64{250000U}, kMs, u64{16666667U}})
    {
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
        {
            INFO("turn " << turn << " algorithm " << static_cast<int>(algorithm));
            CongestionState host = grown;
            host.host_turn_ns = turn;
            host.train_cap = 54U * kMss; // a burst above the initial window unless the flight restarts
            const Controller c(policy_of(algorithm), kMss, &host);
            REQUIRE(c->state().host_turn_ns == turn);
            const auto at = [&](u64 gain)
            {
                return c->window() * gain * (kNanosPerSecond / 100U) / rtt.smoothed_ns;
            };
            c.send(0U, 9U, 0U, 20U * kMss); // packets in flight: no restart
            c->on_limited(CongestionHold::Pacer, 0U);       // the pacer holds the rest
            c.ack(9U, 0U, 10U * kMs, 10U * kMs, 10U * kMs);
            c.send(10U, 10U, 11U * kMs); // from nothing in flight, the pacer having held it
            CHECK(c->pacing_rate(rtt) == at(125U));
            CHECK(c->burst(rtt) > congestion_initial_window(policy_of(algorithm), kMss));
        }
    }
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        constexpr u64 gigabit = 125000000U;
        crd::net::testing::Flow flow(policy_of(algorithm, true), gigabit, 50000U, 262144U);
        flow.set_turn(500000U);
        flow.run(5U * kSecond);
        CHECK(flow.acked_bytes * 100U >= gigabit * 5U * 95U);
    }
    // Prague paces at its own rate, which a restart does not change.
    const Controller prague(policy_of(CongestionAlgorithm::Prague), kMss, &grown);
    const u64 rate = prague->pacing_rate(rtt);
    prague.send(0U, 0U, 0U);
    CHECK(prague->pacing_rate(rtt) == rate);
}

TEST_CASE("congestion: NewReno grows by what is acknowledged, then by a datagram per window, and only when the window "
          "held sending back",
          "[net][net-path][congestion]")
{
    Controller reno(policy_of(CongestionAlgorithm::NewReno));
    // Two packets do not fill the window: their acknowledgement grows nothing (RFC 9002 section 7.8).
    reno.send(0U, 1U, 0U);
    reno.ack(0U, 0U, 100U * kMs, 100U * kMs);
    reno.ack(1U, 0U, 100U * kMs, 100U * kMs);
    CHECK(reno->window() == 12000U);
    CHECK_FALSE(reno->state().limited);
    // A send the window held back lets it grow.
    reno->on_limited(CongestionHold::Window, 100U * kMs);
    reno.send(2U, 2U, 100U * kMs);
    reno.ack(2U, 100U * kMs, 200U * kMs, 100U * kMs);
    CHECK(reno->window() == 13200U);
    // Filling the window is being held by it too.
    reno.send(3U, 13U, 200U * kMs);
    CHECK(reno->state().limited);
    for (u64 n = 3U; n <= 13U; ++n)
    {
        reno.ack(n, 200U * kMs, 300U * kMs, 100U * kMs);
    }
    CHECK(reno->window() == 13200U + 11U * kMss);

    // A loss halves it once per recovery period; acknowledgements of packets sent before the period grow nothing.
    const u64 window = reno->window();
    reno->on_lost(packet(14U, 250U * kMs), 400U * kMs);
    CHECK(reno->window() == window / 2U);
    CHECK(reno->state().slow_start_threshold == window / 2U);
    CHECK(reno->state().phase == CongestionPhase::Recovery);
    CHECK(reno->state().recovery_start_ns == 400U * kMs);
    CHECK(reno->state().reductions == 1U);
    reno->on_lost(packet(15U, 399U * kMs), 401U * kMs); // sent before the period began
    CHECK(reno->window() == window / 2U);
    CHECK(reno->state().reductions == 1U);
    reno.ack(16U, 300U * kMs, 410U * kMs, 100U * kMs);
    CHECK(reno->window() == window / 2U);
    CHECK(reno->state().phase == CongestionPhase::Recovery);

    // A packet sent after the period began ends it; avoidance adds mss * acked / window, its remainder carried.
    reno->on_limited(CongestionHold::Window, 410U * kMs);
    reno.send(17U, 18U, 410U * kMs, 10000U);
    const u64 half = window / 2U;
    reno.ack(17U, 410U * kMs, 510U * kMs, 100U * kMs);
    CHECK(reno->state().phase == CongestionPhase::Avoidance);
    const u64 first = half + kMss * kMss / half;
    CHECK(reno->window() == first);
    reno.ack(18U, 410U * kMs, 511U * kMs, 100U * kMs);
    CHECK(reno->window() == first + (kMss * kMss + kMss * kMss % half) / first);

    // Persistent congestion: the minimum window, the period over, slow start again.
    reno->on_persistent_congestion(600U * kMs);
    CHECK(reno->window() == 2U * kMss);
    CHECK(reno->state().phase == CongestionPhase::SlowStart);
    CHECK(reno->state().recovery_start_ns == kNeverNs);
    CHECK(reno->state().slow_start_threshold == half);
}

TEST_CASE("congestion: a window the sender's storage held back grows in no round the storage held, nor the round after",
          "[net][net-path][congestion]")
{
    // RFC 9002 section 7.8: once the sent-packet storage holds the flight, the window is not what limits it, whatever
    // the pacer held in the same rounds.
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const Controller c(policy_of(algorithm));
        const u64 initial = c->window();
        c->on_limited(CongestionHold::Pacer, 0U);
        c.send(0U, 1U, 0U);
        c.ack(0U, 0U, 100U * kMs, 100U * kMs); // ends the first round, which the pacer held: it grows
        const u64 grown = c->window();
        CHECK(grown > initial);
        CHECK(c->state().limited);
        c->on_limited(CongestionHold::Storage, 100U * kMs);
        c->on_limited(CongestionHold::Pacer, 100U * kMs);
        c->on_limited(CongestionHold::Window, 100U * kMs);
        c.ack(1U, 0U, 101U * kMs, 100U * kMs);
        CHECK(c->window() == grown); // the storage held this round
        c.send(2U, 3U, 101U * kMs, kMss);
        c.ack(2U, 101U * kMs, 201U * kMs, 100U * kMs); // ends it
        CHECK(c->window() == grown);
        c->on_limited(CongestionHold::Pacer, 201U * kMs);
        c.ack(3U, 101U * kMs, 202U * kMs, 100U * kMs);
        CHECK(c->window() == grown); // nor the round after
        c.send(4U, 5U, 202U * kMs, kMss);
        c.ack(4U, 202U * kMs, 302U * kMs, 100U * kMs); // ends it
        CHECK(c->window() == grown);
        c->on_limited(CongestionHold::Pacer, 302U * kMs);
        c.ack(5U, 202U * kMs, 303U * kMs, 100U * kMs);
        CHECK(c->window() > grown); // a round with no storage hold after one with none: the pacer's hold counts again
    }
    // BBR's window is its model's; the storage marks no round as held by its window.
    const Controller bbr(policy_of(CongestionAlgorithm::Bbr));
    bbr->on_limited(CongestionHold::Storage, 0U);
    bbr->on_limited(CongestionHold::Pacer, 0U);
    CHECK_FALSE(bbr->state().limited);
    bbr->on_limited(CongestionHold::Window, 0U);
    CHECK(bbr->state().limited);
}

TEST_CASE("congestion: a window grows no more once the data runs out under half of it, until a flight reaches half "
          "of it again or a round passes without the data running out",
          "[net][net-path][congestion]")
{
    // RFC 9002 section 7.8 and RFC 7661 section 4.3: a flight the peer's credit or the application holds under half
    // the window does not use it, whatever the pacer held; one the pacer alone holds there, as a coarse host's turns
    // and train cap shape it, does.
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const Controller paced(policy_of(algorithm));
        const u64 initial = paced->window();
        REQUIRE(initial == 10U * kMss);
        paced.send(0U, 3U, 0U); // 4 of the 10 datagrams
        paced->on_limited(CongestionHold::Pacer, 0U);
        paced.ack(0U, 0U, 100U * kMs, 100U * kMs);
        CHECK(paced->window() > initial);

        const Controller c(policy_of(algorithm));
        c.send(0U, 3U, 0U);
        c->on_limited(CongestionHold::Pacer, 0U);
        c->on_app_limited(4U * kMss);          // then the data ran out
        c.ack(0U, 0U, 100U * kMs, 100U * kMs); // ends the first round
        CHECK(c->window() == initial);
        CHECK(c->state().limited); // the burst still reads the hold
        c.ack(1U, 0U, 100U * kMs, 100U * kMs);
        CHECK(c->window() == initial);
        // A flight that reaches half of it: each acknowledgement grows it again.
        c.send(4U, 9U, 100U * kMs, 2U * kMss); // 8 datagrams in flight
        c->on_limited(CongestionHold::Pacer, 100U * kMs);
        c.ack(2U, 0U, 101U * kMs, 100U * kMs);
        c.ack(3U, 0U, 101U * kMs, 100U * kMs);
        const u64 grown = c->window();
        CHECK(grown > initial);
        // Dry again under half: no growth, through the round's end and the next round's acknowledgements.
        c->on_app_limited(2U * kMss);
        for (u64 n = 4U; n <= 9U; ++n)
        {
            c.ack(n, 100U * kMs, 200U * kMs, 100U * kMs);
        }
        CHECK(c->window() == grown);
        // Dry at half the window or more: the window is in use, and grows.
        REQUIRE(grown % 2U == 0U);
        c->on_app_limited(grown / 2U);
        c.send(10U, 10U, 200U * kMs);
        c->on_limited(CongestionHold::Pacer, 200U * kMs);
        c.ack(10U, 200U * kMs, 300U * kMs, 100U * kMs);
        const u64 again = c->window();
        CHECK(again > grown);
        // The window's own hold: the flight that fills it ends the dry phase.
        c->on_app_limited(kMss);
        c.send(11U, 11U, 300U * kMs, again - kMss);
        c.ack(11U, 300U * kMs, 400U * kMs, 100U * kMs);
        const u64 held = c->window();
        CHECK(held > again);
        // Dry once more; the round it ran dry in ends dry, and a whole round in which the pacer alone held a small
        // flight (data waiting) ends the phase.
        c->on_app_limited(kMss);
        c.send(12U, 13U, 400U * kMs);
        c->on_limited(CongestionHold::Pacer, 400U * kMs);
        c.ack(12U, 400U * kMs, 500U * kMs, 100U * kMs);
        CHECK(c->window() == held);
        c.send(14U, 15U, 500U * kMs);
        c->on_limited(CongestionHold::Pacer, 500U * kMs);
        c.ack(13U, 400U * kMs, 501U * kMs, 100U * kMs);
        c.ack(14U, 500U * kMs, 600U * kMs, 100U * kMs); // ends the round without a dry report
        CHECK(c->window() == held);
        c.ack(15U, 500U * kMs, 601U * kMs, 100U * kMs);
        CHECK(c->window() > held);
    }
    // A live swap between window controllers keeps the phase, as the round before its first: the round trip that
    // round lasts past its first send stands for the round after the one the data ran out in, and ends the phase
    // unless the data runs out again.
    const CongestionAlgorithm swaps[3U][2U] = {{CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno},
                                               {CongestionAlgorithm::NewReno, CongestionAlgorithm::Prague},
                                               {CongestionAlgorithm::Prague, CongestionAlgorithm::Cubic}};
    for (const auto& swap : swaps)
    {
        INFO("swap " << static_cast<int>(swap[0]) << " to " << static_cast<int>(swap[1]));
        CongestionState held;
        {
            const Controller from(policy_of(swap[0]));
            from.send(0U, 3U, 0U);
            from->on_limited(CongestionHold::Pacer, 0U);
            from->on_app_limited(4U * kMss);
            held = from->state();
        }
        CHECK(held.dry);
        CHECK(held.limited);
        const Controller c(policy_of(swap[1]), kMss, &held);
        CHECK(c->state().dry);
        for (u64 n = 0U; n <= 3U; ++n)
        {
            c.ack(n, 0U, 100U * kMs, 100U * kMs);
        }
        CHECK(c->window() == held.window);
        c.send(4U, 5U, 100U * kMs);
        c->on_limited(CongestionHold::Pacer, 100U * kMs);
        c.ack(4U, 100U * kMs, 200U * kMs, 100U * kMs); // ends its first round with no dry report: the phase ends
        CHECK(c->window() == held.window);
        CHECK_FALSE(c->state().dry);
        c.ack(5U, 100U * kMs, 201U * kMs, 100U * kMs); // the pacer held that round
        CHECK(c->window() > held.window);
    }
}

TEST_CASE("congestion: from version 12 a window the data left unused is cut from the flight in use, never under the "
          "initial window",
          "[net][net-path][congestion]")
{
    // RFC 9438 section 4.6 and RFC 5681 reduce the flight, and RFC 9002 section 7.8 counts no window the data left
    // unused: where the application or the peer's credit ran out over half the window and the window held no send
    // that round or the one before, the cut starts from the largest flight of those rounds. The pacer's hold alone,
    // the window's own hold and the non-validated phase keep version 11's cut from the window.
    enum class Ending : crd::u8
    {
        RanOut, // the pacer held, then the data ran out over half the window
        Paced,  // the pacer alone held, the data never ran out
        Filled, // the window held its last send
        Dry,    // the data ran out under half the window
    };
    enum class Event : crd::u8
    {
        Loss,   // the second round's last packet is lost
        Mark,   // a CE mark arrives instead
        Undone, // the loss, then its packet acknowledged after all
    };
    // A first round of 8 datagrams grows the window from 10 datagrams to 18; the second sends `sent`, ends as `last`
    // says, and meets `event`.
    const auto lose = [](CongestionAlgorithm algorithm, u32 version, Ending last, u64 sent, Event event = Event::Loss)
    {
        CongestionPolicy policy = policy_of(algorithm);
        policy.version = version;
        const Controller c(policy);
        c.send(0U, 7U, 0U);
        c->on_limited(CongestionHold::Pacer, 0U);
        if (last != Ending::Paced)
        {
            c->on_app_limited(8U * kMss); // the data ran out over half the window: it grows
        }
        for (u64 n = 0U; n <= 7U; ++n)
        {
            c.ack(n, 0U, 100U * kMs, 100U * kMs);
        }
        REQUIRE(c->window() == 18U * kMss);
        c.send(8U, 7U + sent, 100U * kMs);
        if (last != Ending::Filled)
        {
            c->on_limited(CongestionHold::Pacer, 100U * kMs);
        }
        if (last == Ending::RanOut)
        {
            c->on_app_limited(sent * kMss);
        }
        else if (last == Ending::Dry)
        {
            c->on_app_limited(kMss);
        }
        if (event == Event::Mark)
        {
            c->on_ecn(1U, 1U, 100U * kMs, 150U * kMs);
        }
        else
        {
            c->on_lost(packet(7U + sent, 100U * kMs), 150U * kMs);
        }
        CHECK(c->state().reductions == 1U);
        CHECK(c->state().slow_start_threshold == c->window());
        if (event == Event::Undone)
        {
            c->on_spurious(packet(7U + sent, 100U * kMs), 150U * kMs, 160U * kMs);
            CHECK(c->state().undone == 1U);
        }
        return c->window();
    };
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const auto cut = [&](u64 from)
        {
            return (algorithm == CongestionAlgorithm::Cubic) ? from * 7U / 10U : from / 2U;
        };
        const u64 window = 18U * kMss;
        for (const Ending last : {Ending::RanOut, Ending::Paced, Ending::Filled, Ending::Dry})
        {
            INFO("ending " << static_cast<int>(last));
            const u64 sent = (last == Ending::Filled) ? 18U : 14U;
            CHECK(lose(algorithm, 11U, last, sent) == cut(window));
            CHECK(lose(algorithm, 12U, last, sent) == cut((last == Ending::RanOut) ? sent * kMss : window));
        }
        // A flight of 9 datagrams is half the window, in use, but under the initial window of 10: the cut starts there.
        CHECK(lose(algorithm, 12U, Ending::RanOut, 9U) == cut(10U * kMss));
        CHECK(lose(algorithm, 11U, Ending::RanOut, 9U) == cut(window));
        // An undo gives back the window before the cut, not the flight it started from.
        CHECK(lose(algorithm, 12U, Ending::RanOut, 14U, Event::Undone) == window);
        if (algorithm != CongestionAlgorithm::Prague) // Prague answers a mark by its own alpha
        {
            // A CE mark is a congestion event as a loss is (RFC 9002 appendix B.7): the same cut.
            CHECK(lose(algorithm, 12U, Ending::RanOut, 14U, Event::Mark) == cut(14U * kMss));
            CHECK(lose(algorithm, 11U, Ending::RanOut, 14U, Event::Mark) == cut(window));
        }
    }
    // A live swap carries no word of which hold the rounds before it saw: the first round after one keeps the cut
    // from the window, and a round of its own in which the data ran out cuts from the flight again.
    for (const bool own_round : {false, true})
    {
        INFO("own round " << own_round);
        CongestionState held;
        {
            const Controller from(policy_of(CongestionAlgorithm::Cubic));
            from.send(0U, 7U, 0U);
            from->on_limited(CongestionHold::Pacer, 0U);
            from->on_app_limited(8U * kMss);
            for (u64 n = 0U; n <= 7U; ++n)
            {
                from.ack(n, 0U, 100U * kMs, 100U * kMs);
            }
            from.send(8U, 21U, 100U * kMs);
            from->on_limited(CongestionHold::Pacer, 100U * kMs);
            from->on_app_limited(14U * kMss);
            held = from->state();
        }
        REQUIRE(held.window == 18U * kMss);
        const Controller c(policy_of(CongestionAlgorithm::NewReno), kMss, &held);
        u64 in_use = 0U;
        if (own_round)
        {
            for (u64 n = 8U; n <= 21U; ++n)
            {
                c.ack(n, 100U * kMs, 200U * kMs, 100U * kMs); // the held rounds grow it: 32 datagrams
            }
            REQUIRE(c->window() == 32U * kMss);
            c.send(22U, 38U, 200U * kMs); // 17 datagrams, over half of it
            in_use = 17U * kMss;
            c->on_limited(CongestionHold::Pacer, 200U * kMs);
            c->on_app_limited(in_use);
            c.ack(22U, 200U * kMs, 300U * kMs, 100U * kMs); // ends its first round
        }
        else
        {
            c->on_limited(CongestionHold::Pacer, 100U * kMs);
            c->on_app_limited(14U * kMss); // the swapped flight, over half the window
        }
        const u64 window = c->window();
        c->on_lost(packet(39U, 300U * kMs), 350U * kMs);
        CHECK(c->window() == (own_round ? in_use : window) / 2U);
    }
}

TEST_CASE("congestion: from version 13 a coarse host's train cap learns what a turn drains while a queue stands",
          "[net][net-path][congestion]")
{
    // A host whose 1 ms or 750 us turn sends a train past what its 1 Gbit/s link drains in a turn (125,000 and 93,750
    // bytes) queues the excess each turn until a probe overflows the 256 KiB buffer; version 12 learns that from the
    // losses, version 13 from the queue under the train heads' RTT before them. A 500 us host's trains are a send
    // quantum (64,800 bytes, which the turn's 62,500 never passes) and a 2 ms host's never outrun its 250,000: both
    // teach nothing, and run as version 12.
    struct Run
    {
        u64 acked = 0U;
        u64 dropped = 0U;
        u64 reductions = 0U;
        u64 cap = 0U;
    };
    const auto run = [](CongestionAlgorithm algorithm, u32 version, u64 one_way, u64 turn, u32 swap_to = 0U)
    {
        CongestionPolicy policy = policy_of(algorithm, true);
        policy.version = version;
        crd::net::testing::Flow flow(policy, 125000000U, one_way, 262144U);
        flow.set_turn(turn);
        if (swap_to == 0U)
        {
            flow.run(4U * kSecond);
        }
        else
        {
            // A live swap at 2 s carries the cap and the turn (CongestionState) but not what a turn drains, which the
            // new controller reads again over its first standing turns.
            flow.run(2U * kSecond);
            policy.version = swap_to;
            flow.swap(policy);
            flow.run(4U * kSecond);
        }
        return Run{flow.acked_bytes, flow.dropped, flow.ctl->state().reductions, flow.ctl->state().train_cap};
    };
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        for (const u64 turn : {kMs, 3U * kMs / 4U})
        {
            INFO("turn " << turn);
            const Run twelve = run(algorithm, 12U, kMs, turn);
            const Run thirteen = run(algorithm, 13U, kMs, turn);
            CHECK(thirteen.reductions * 4U <= twelve.reductions); // 1 or 2 against 8 to 10
            CHECK(thirteen.dropped < twelve.dropped);
            CHECK(thirteen.acked >= twelve.acked);
            // Swapped in at 2 s, from version 12 or from itself, it learns the drain again within the run.
            for (const u32 from : {12U, 13U})
            {
                INFO("swapped from " << from);
                const Run swapped = run(algorithm, from, kMs, turn, 13U);
                CHECK(swapped.reductions < twelve.reductions);
                CHECK((from == 12U || swapped.reductions <= thirteen.reductions + 1U));
                CHECK(swapped.cap + 3U * kMss >= ((turn == kMs) ? 125000U : 93750U));
                CHECK(swapped.cap <= ((turn == kMs) ? 125000U : 93750U) + 3U * kMss);
            }
        }
        // The cap a 1 ms host learns is the link's 125,000 bytes a turn, to a datagram.
        const Run taught = run(algorithm, 13U, kMs, kMs);
        CHECK(taught.cap + kMss >= 125000U);
        CHECK(taught.cap <= 125000U + kMss);
        // Over a 20 ms path the lesson judges a loss of a train sent before it by the length proven then, and drops
        // no more than version 12 (224 against 234 at 1 ms; one that judged it by the length taught dropped 359).
        for (const u64 turn : {kMs, 3U * kMs / 4U})
        {
            INFO("20 ms path, turn " << turn);
            const Run twelve = run(algorithm, 12U, 10U * kMs, turn);
            const Run thirteen = run(algorithm, 13U, 10U * kMs, turn);
            CHECK(thirteen.dropped < twelve.dropped);
            CHECK(thirteen.reductions <= twelve.reductions);
            CHECK(thirteen.acked * 1000U >= twelve.acked * 999U);
        }
        for (const u64 turn : {kMs / 2U, 2U * kMs})
        {
            INFO("untaught turn " << turn);
            const Run twelve = run(algorithm, 12U, kMs, turn);
            const Run thirteen = run(algorithm, 13U, kMs, turn);
            CHECK(thirteen.acked == twelve.acked);
            CHECK(thirteen.dropped == twelve.dropped);
            CHECK(thirteen.reductions == twelve.reductions);
            CHECK(thirteen.cap == twelve.cap);
        }
        // From version 16 a turn that drains under a train teaches one train while its heads stand past both ends'
        // turn waits, as the 500 us host's do here (1.5 ms over the base); its trains here are a train already, so
        // nothing moves (a 500 us host whose cap grew past a train is the QUIC executor case's), nor for the 2 ms
        // host, whose turn drains past a train.
        for (const u64 turn : {kMs / 2U, 2U * kMs})
        {
            INFO("version 16, turn " << turn);
            const Run fifteen = run(algorithm, 15U, kMs, turn);
            const Run sixteen = run(algorithm, 16U, kMs, turn);
            CHECK(sixteen.acked == fifteen.acked);
            CHECK(sixteen.dropped == fifteen.dropped);
            CHECK(sixteen.reductions == fifteen.reductions);
            CHECK(sixteen.cap == fifteen.cap);
        }
        // From version 17 the first drain reading counts the standing turns that span eight send quanta, two at
        // least: a host turning every quantum or finer counts eight as before, and a slower one costs nothing here.
        for (const u64 turn : {3U * kMs / 4U, kMs, 2U * kMs, 4U * kMs})
        {
            INFO("version 17, turn " << turn);
            const Run sixteen = run(algorithm, 16U, kMs, turn);
            const Run seventeen = run(algorithm, 17U, kMs, turn);
            if (turn <= kMs)
            {
                CHECK(seventeen.acked == sixteen.acked);
                CHECK(seventeen.dropped == sixteen.dropped);
                CHECK(seventeen.reductions == sixteen.reductions);
                CHECK(seventeen.cap == sixteen.cap);
            }
            CHECK(seventeen.acked >= sixteen.acked);
            CHECK(seventeen.dropped <= sixteen.dropped);
            CHECK(seventeen.reductions <= sixteen.reductions);
        }
        // A host turning once a 60 Hz frame over 100 Mbit/s, a 20 ms path and a 512 KiB queue counted eight turns,
        // 133 ms, while its trains filled the queue, and learnt the link's turn from the loss; two turns teach it
        // before, with fewer drops and reductions and no less delivered.
        Run frames[2] = {};
        for (const u32 version : {16U, 17U})
        {
            CongestionPolicy policy = policy_of(algorithm, true);
            policy.version = version;
            crd::net::testing::Flow flow(policy, 12500000U, 20U * kMs, 524288U);
            flow.set_turn(16666667U);
            flow.run(10U * kSecond);
            frames[version - 16U] =
                Run{flow.acked_bytes, flow.dropped, flow.ctl->state().reductions, flow.ctl->state().train_cap};
        }
        INFO("60 Hz: version 16 dropped " << frames[0].dropped << ", version 17 " << frames[1].dropped);
        CHECK(frames[1].dropped < frames[0].dropped);
        CHECK(frames[1].reductions < frames[0].reductions);
        CHECK(frames[1].acked >= frames[0].acked);
        // From version 18 a packet a lesson's own turn sent is judged by the drain the lesson read. On these exact
        // turns no such packet is lost after a cut, so each run is version 17's to the byte (the QUIC executor case's
        // jittered 60 Hz host is one that is, and gains).
        for (const u64 turn : {3U * kMs / 4U, kMs, 2U * kMs, 4U * kMs})
        {
            INFO("version 18, turn " << turn);
            const Run seventeen = run(algorithm, 17U, kMs, turn);
            const Run eighteen = run(algorithm, 18U, kMs, turn);
            CHECK(eighteen.acked == seventeen.acked);
            CHECK(eighteen.dropped == seventeen.dropped);
            CHECK(eighteen.reductions == seventeen.reductions);
            CHECK(eighteen.cap == seventeen.cap);
        }
    }
}

TEST_CASE("congestion: a Retry's reset starts the window controllers' rounds, holds and dry phase over",
          "[net][net-path][congestion]")
{
    // RFC 9002 section 6.3: the packets before a Retry are discarded, so nothing that held them (the window, the
    // pacer, the storage, data that ran out) holds or frees the flight after it. A window the window held before the
    // Retry grew from its initial one on the first acknowledgement of a flight far under it (the congestion fuzzer).
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        {
            const Controller c(policy_of(algorithm));
            const u64 initial = c->window();
            c.send(0U, 11U, 0U); // past the window, and the pacer holds the rest
            c->on_limited(CongestionHold::Pacer, 0U);
            CHECK(c->state().limited);
            c->reset(10U * kMs);
            CHECK(c->window() == initial);
            CHECK_FALSE(c->state().limited);
            // Two packets after it, far under the window, and their acknowledgements: nothing held them.
            c.send(12U, 13U, 20U * kMs);
            // The first packet after it restarts from nothing in flight, paced at one window per smoothed RTT (its
            // first round's), though the pacer held the flight before the Retry.
            if (algorithm != CongestionAlgorithm::Prague)
            {
                const QuicRtt rtt = rtt_of(100U * kMs, 100U * kMs);
                CHECK(c->pacing_rate(rtt) == initial * 10U);
            }
            c.ack(12U, 20U * kMs, 120U * kMs, 100U * kMs);
            c.ack(13U, 20U * kMs, 121U * kMs, 100U * kMs);
            CHECK(c->window() == initial);
        }
        // The storage's hold and a dry phase end with the Retry: a flight the window holds after it grows at once.
        const Controller c(policy_of(algorithm));
        const u64 initial = c->window();
        c.send(0U, 11U, 0U);
        c->on_limited(CongestionHold::Storage, 0U);
        c->on_app_limited(kMss);
        CHECK(c->state().stored);
        CHECK(c->state().dry);
        c->reset(10U * kMs);
        CHECK_FALSE(c->state().stored);
        CHECK_FALSE(c->state().dry);
        c.send(14U, 30U, 130U * kMs);
        c.ack(14U, 130U * kMs, 230U * kMs, 100U * kMs);
        CHECK(c->window() > initial);
    }
}

TEST_CASE("congestion: a live swap carries the rounds the window, the pacer or the storage held as the round before "
          "the new controller's first",
          "[net][net-path][congestion]")
{
    // RFC 9002 section 7.8 across a swap: a hold reaches one round past the one it came in, never two.
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CongestionState held;
        {
            const Controller from(policy_of(CongestionAlgorithm::Cubic));
            from.send(0U, 3U, 0U);
            from->on_limited(CongestionHold::Pacer, 0U);
            held = from->state();
        }
        CHECK(held.limited);
        CHECK_FALSE(held.stored);
        const Controller c(policy_of(algorithm), kMss, &held);
        CHECK(c->state().limited);
        c.ack(0U, 0U, 100U * kMs, 100U * kMs); // the cut round's: it grows
        const u64 grown = c->window();
        CHECK(grown > held.window);
        c.send(4U, 4U, 100U * kMs, 3U * kMss);
        c.ack(1U, 0U, 101U * kMs, 100U * kMs);
        CHECK(c->window() > grown);
        c.ack(4U, 100U * kMs, 200U * kMs, 100U * kMs); // ends the first round, which nothing held
        const u64 first = c->window();
        CHECK_FALSE(c->state().limited);
        c.send(5U, 5U, 200U * kMs, kMss);
        c.ack(2U, 0U, 201U * kMs, 100U * kMs);
        c.ack(3U, 0U, 201U * kMs, 100U * kMs);
        CHECK(c->window() == first); // the second does not grow
    }
    // The storage's hold: the window grows neither in the new controller's first round nor, with the pacer holding
    // it, before that round ends; the round after, with no storage hold, the pacer's counts again.
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        INFO("stored, to algorithm " << static_cast<int>(algorithm));
        CongestionState held;
        {
            const Controller from(policy_of(CongestionAlgorithm::NewReno));
            from.send(0U, 3U, 0U);
            from->on_limited(CongestionHold::Pacer, 0U);
            from->on_limited(CongestionHold::Storage, 0U);
            held = from->state();
        }
        CHECK(held.stored);
        const Controller c(policy_of(algorithm), kMss, &held);
        CHECK(c->state().stored);
        c.ack(0U, 0U, 100U * kMs, 100U * kMs);
        c.send(4U, 4U, 100U * kMs, 3U * kMss);
        c->on_limited(CongestionHold::Pacer, 100U * kMs);
        c.ack(1U, 0U, 101U * kMs, 100U * kMs);
        c.ack(4U, 100U * kMs, 200U * kMs, 100U * kMs); // ends the first round
        CHECK(c->window() == held.window);
        CHECK_FALSE(c->state().stored);
        c.send(5U, 5U, 200U * kMs, 2U * kMss);
        c->on_limited(CongestionHold::Pacer, 200U * kMs);
        c.ack(2U, 0U, 201U * kMs, 100U * kMs);
        CHECK(c->window() > held.window);
    }
}

TEST_CASE("congestion: BBR reads the sampler's application-limited mark and reports no window controller's holds",
          "[net][net-path][congestion]")
{
    // BBR reads the sampler's mark; the call changes nothing of its own.
    const Controller bbr(policy_of(CongestionAlgorithm::Bbr));
    const CongestionState held = bbr->state();
    bbr->on_app_limited(0U);
    CHECK(bbr->window() == held.window);
    bbr->on_limited(CongestionHold::Storage, 0U);
    CHECK_FALSE(bbr->state().dry);
    CHECK_FALSE(bbr->state().stored);
}

TEST_CASE("congestion: slow start without pacing grows by at most eight datagrams an acknowledgement under HyStart++",
          "[net][net-path][congestion]")
{
    for (const bool pacing : {true, false})
    {
        Controller reno(policy_of(CongestionAlgorithm::NewReno, true, pacing));
        reno.send(0U, 9U, 0U);
        for (u64 n = 0U; n <= 9U; ++n)
        {
            reno->on_acked(packet(n, 0U), 100U * kMs);
        }
        reno->on_ack_end(rtt_of(100U * kMs, 100U * kMs), true, 0U, 100U * kMs);
        CHECK(reno->window() == (pacing ? 24000U : 12000U + 8U * kMss));
    }
}

TEST_CASE("congestion: HyStart++ enters its conservative phase on a rise in the round's minimum RTT, leaves it when "
          "the rise goes unless its data ran out, and reaches avoidance after five rounds",
          "[net][net-path][congestion]")
{
    // Arms: 0 five CSS rounds to avoidance; 1 the rise goes; 2 and 3 it goes in a round whose data ran out (2) or after
    // one (3), which from version 14 resumes nothing (the sender's own stop drained the queue) and version 13 resumes.
    for (const u32 arm : {0U, 1U, 2U, 3U})
    {
        for (const u32 version : {kCongestionInterfaceVersion, 13U})
        {
            if (version != kCongestionInterfaceVersion && arm < 2U)
            {
                continue;
            }
            CongestionPolicy policy = policy_of(CongestionAlgorithm::NewReno, true);
            policy.version = version;
            Controller reno(policy);
            // Round 1 is the first packet; round 2 the rest of the first flight, every sample 100 ms.
            reno.send(0U, 9U, 0U);
            for (u64 n = 0U; n <= 9U; ++n)
            {
                reno.ack(n, 0U, 100U * kMs, 100U * kMs);
            }
            CHECK(reno->window() == 24000U);
            // Round 3 at 120 ms: past 100 + 12.5 ms once eight samples are in, so CSS from the eighth on (a quarter).
            reno.send(10U, 19U, 100U * kMs);
            reno->on_limited(CongestionHold::Window, 100U * kMs);
            if (arm == 3U)
            {
                reno->on_app_limited(reno->window()); // round 2's data ran out, its flight over half the window
            }
            reno.ack(10U, 100U * kMs, 220U * kMs, 120U * kMs); // ends round 2, whose minimum stays 100 ms
            CHECK(reno->state().phase == CongestionPhase::SlowStart);
            for (u64 n = 11U; n <= 17U; ++n)
            {
                reno.ack(n, 100U * kMs, 220U * kMs, 120U * kMs);
            }
            CHECK(reno->state().phase == CongestionPhase::SlowStart);
            CHECK(reno->window() == 33600U);
            reno.ack(18U, 100U * kMs, 220U * kMs, 120U * kMs);
            CHECK(reno->state().phase == CongestionPhase::ConservativeSlowStart);
            CHECK(reno->window() == 33900U);
            reno.ack(19U, 100U * kMs, 220U * kMs, 120U * kMs);
            CHECK(reno->window() == 34200U);
            CHECK(reno->state().slow_start_threshold == kCongestionMaxWindow);

            if (arm != 0U)
            {
                // A sample under the baseline once the round holds eight: the rise was not lasting, unless the data ran
                // out in this round or the one before (from version 14).
                reno.send(20U, 29U, 220U * kMs);
                reno->on_limited(CongestionHold::Window, 220U * kMs);
                if (arm == 2U)
                {
                    reno->on_app_limited(reno->window());
                }
                reno.ack(20U, 220U * kMs, 320U * kMs, 100U * kMs);
                const bool resumed = arm == 1U || version < 14U;
                CHECK(reno->state().phase ==
                      (resumed ? CongestionPhase::SlowStart : CongestionPhase::ConservativeSlowStart));
                CHECK(reno->window() == (resumed ? 35400U : 34500U));
                continue;
            }
            // Five CSS rounds, a quarter of every acknowledged byte each, then avoidance with the threshold there.
            u64 now = 220U * kMs;
            for (u64 first = 20U; first <= 50U; first += 10U)
            {
                reno.send(first, first + 9U, now);
                reno->on_limited(CongestionHold::Window, now);
                for (u64 n = first; n <= first + 9U; ++n)
                {
                    reno.ack(n, now, now + 120U * kMs, 120U * kMs);
                }
                now += 120U * kMs;
                CHECK(reno->state().phase == CongestionPhase::ConservativeSlowStart);
            }
            reno.send(60U, 69U, now);
            reno->on_limited(CongestionHold::Window, now);
            reno.ack(60U, now, now + 120U * kMs, 120U * kMs);
            CHECK(reno->state().phase == CongestionPhase::Avoidance);
            CHECK(reno->window() == 34200U + 41U * 300U);
            CHECK(reno->state().slow_start_threshold == reno->window());
            reno.ack(61U, now, now + 121U * kMs, 120U * kMs);
            CHECK(reno->window() == 46500U + kMss * kMss / 46500U);
            // A loss sets the threshold: HyStart++ runs in the first slow start alone, so a round of RTTs far above the
            // last round's grows by every byte.
            reno->on_lost(packet(62U, now), now + 200U * kMs);
            reno->on_persistent_congestion(now + 200U * kMs);
            reno.send(70U, 79U, now + 300U * kMs);
            for (u64 n = 70U; n <= 79U; ++n)
            {
                reno.ack(n, now + 300U * kMs, now + 600U * kMs, 300U * kMs);
            }
            CHECK(reno->state().phase == CongestionPhase::SlowStart);
            CHECK(reno->window() == 2U * kMss + 10U * kMss);
        }
    }
}

TEST_CASE("congestion: on a deep queue that never drops HyStart++ alone ends slow start, entering its conservative "
          "phase the round after a window stands 4 ms of queue and leaving it at most 1.25^5 above",
          "[net][net-path][congestion]")
{
    // The QUIC board's lossless netem row (1 Gbit/s, 10 ms each way, 100,000 datagrams of queue: over a second) at a
    // tenth and two fifths of its rate, the same 20 ms path, a 64 MiB queue. No loss ends slow start, so RFC 9406
    // does: its rise is max(20 ms / 8, 4 ms) over the last round's minimum. A round's first packet leaves as the
    // round before's first is acknowledged and queues behind the rest of it, so a round's minimum is the queue the
    // round before left, its window less the path's bytes in flight (BDP). The rise shows in the round after the first
    // whose window passes the BDP plus 4 ms of the link (W), and that round starts at twice its window: the phase
    // begins between 2W and 4W (a doubling's step), plus the eight samples' growth. One doubling (at most 2W) was this
    // case's first bound, written before the run and wrong by that round: HEAD (d0d43e3b) entered at 3.07 and 2.81
    // BDPs. The queue only grows while the window is past the BDP, so the rise lasts (no return to slow start), and the
    // phase grows a quarter of what a round acknowledges (at most a quarter of the window) for the rest of its first
    // round and four more: at most 1.25^5 of its entry, in at least four round trips of the path. On the board at
    // 1 Gbit/s (2W to 4W: 6 to 12 MB) a trace read crd-net's entries at 6.03 and 6.08 MB (2026-12-06); there its
    // data then runs out each round (stream credit or send buffer), which this bulk flow does not model.
    constexpr u64 one_way_ns = 10U * kMs;
    constexpr u64 rise_ns = 4U * kMs;
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const u64 rate : {u64{12500000U}, u64{50000000U}})
        {
            const u64 bdp = rate * 2U * one_way_ns / kSecond;
            crd::net::testing::Flow flow(policy_of(algorithm, true), rate, one_way_ns, u64{64} << 20U);
            u64 entered = 0U;
            u64 entered_ns = 0U;
            u64 left = 0U;
            u64 left_ns = 0U;
            u64 resumed = 0U;
            const auto watch = [&]
            {
                const CongestionPhase phase = flow.ctl->state().phase;
                if (entered == 0U && phase == CongestionPhase::ConservativeSlowStart)
                {
                    entered = flow.ctl->window();
                    entered_ns = flow.now;
                }
                else if (entered != 0U && left == 0U && phase == CongestionPhase::SlowStart)
                {
                    ++resumed;
                }
                else if (left == 0U && phase == CongestionPhase::Avoidance)
                {
                    left = flow.ctl->state().slow_start_threshold;
                    left_ns = flow.now;
                }
            };
            for (u64 until = 100U * kMs; left == 0U && until <= 10U * kSecond; until += 100U * kMs)
            {
                flow.run(until, watch);
            }
            INFO("algorithm " << static_cast<int>(algorithm) << ", " << rate << " bytes a second: BDP " << bdp
                              << ", entry " << entered << " at " << entered_ns << " ns, exit " << left << " at "
                              << left_ns << " ns, " << resumed << " ACKs back in slow start, queue at most "
                              << flow.max_queue);
            const u64 standing = bdp + rate * rise_ns / kSecond;
            CHECK(entered >= 2U * standing);
            CHECK(entered <= 4U * standing + 8U * kMss);
            CHECK(resumed == 0U);
            CHECK(left > entered);
            CHECK(left * 1024U <= entered * 3125U);
            CHECK(left_ns >= entered_ns + 4U * 2U * one_way_ns);
            CHECK(flow.dropped == 0U);
            CHECK(flow.ctl->state().reductions == 0U);
        }
    }
}

TEST_CASE("congestion: CUBIC follows RFC 9438's curve from W_max, in the integers every platform computes alike",
          "[net][net-path][congestion]")
{
    // Window 120000 bytes, then a loss: W_max 120000, the window 0.7 of it, K = cbrt(36000 / 1200 / 0.4) s = 4.2172 s
    // (4318 steps of 2^-10 s). The windows below are what the per-acknowledgement rule of sections 4.2 to 4.5 gives;
    // the curve itself agrees with 0.4 * (t - K)^3 * 1200 + 120000 in doubles within one byte at every point checked
    // (86501 at t + RTT = 0.1 s, 105462 at 1.1 s, 119331 at 3.1 s, 120330 at 5.1 s, 123203 at 6.1 s).
    CongestionState seed;
    seed.window = 120000U;
    Controller cubic(policy_of(CongestionAlgorithm::Cubic), kMss, &seed);
    cubic->on_sent(packet(0U, kSecond), 120000U, kSecond);
    cubic->on_lost(packet(0U, kSecond), 2U * kSecond);
    CHECK(cubic->window() == 84000U);
    CHECK(cubic->state().slow_start_threshold == 84000U);
    const u64 start = 3U * kSecond;
    u64 number = 1U;
    const auto step = [&](u64 now)
    {
        cubic->on_limited(CongestionHold::Window, now);
        cubic->on_sent(packet(number, now), 60000U, now);
        cubic.ack(number, now, now, 100U * kMs);
        ++number;
    };
    step(start);
    CHECK(cubic->window() == 84035U);
    CHECK(cubic->state().phase == CongestionPhase::Avoidance);
    for (u64 i = 1U; i <= 600U; ++i)
    {
        step(start + i * 10U * kMs);
        if (i == 100U)
        {
            CHECK(cubic->window() == 95027U); // concave, toward W_max
        }
        if (i == 300U)
        {
            CHECK(cubic->window() == 114314U);
        }
        if (i == 422U)
        {
            CHECK(cubic->window() == 118320U); // the plateau at K
        }
    }
    CHECK(cubic->window() == 120814U); // convex past W_max
}

TEST_CASE("congestion: CUBIC's Reno-friendly estimate leads where the curve is slow, and fast convergence lowers W_max",
          "[net][net-path][congestion]")
{
    // A small window with a short RTT: the estimate grows 9/17 datagram per window acknowledged and leads the curve.
    CongestionState small;
    small.window = 12000U;
    Controller cubic(policy_of(CongestionAlgorithm::Cubic), kMss, &small);
    cubic->on_lost(packet(0U, 0U), 2U * kSecond);
    CHECK(cubic->window() == 8400U);
    for (u64 i = 0U; i <= 200U; ++i)
    {
        const u64 now = 3U * kSecond + i * kMs;
        cubic->on_limited(CongestionHold::Window, now);
        cubic->on_sent(packet(i + 1U, now), 6000U, now);
        cubic.ack(i + 1U, now, now, 10U * kMs, 10U * kMs);
        if (i == 0U)
        {
            CHECK(cubic->window() == 8490U);
        }
        if (i == 50U)
        {
            CHECK(cubic->window() == 12369U); // the estimate passed the window before the loss: alpha 1 from there
        }
    }
    CHECK(cubic->window() == 24206U);

    // A second loss below W_max: with fast convergence W_max is 0.85 of the window, without it the window.
    for (const bool fast : {true, false})
    {
        CongestionPolicy policy = policy_of(CongestionAlgorithm::Cubic);
        policy.fast_convergence = fast;
        CongestionState seed;
        seed.window = 120000U;
        Controller c(policy, kMss, &seed);
        c->on_lost(packet(0U, 0U), 2U * kSecond);
        c->on_limited(CongestionHold::Window, 3U * kSecond);
        c.send(1U, 1U, 3U * kSecond, 60000U);
        c.ack(1U, 3U * kSecond, 3U * kSecond, 100U * kMs);
        CHECK(c->window() == 84035U);
        c->on_lost(packet(2U, 3U * kSecond), 3500U * kMs);
        CHECK(c->window() == 58824U);
        u64 n = 3U;
        const auto step = [&](u64 now)
        {
            c->on_limited(CongestionHold::Window, now);
            c.send(n, n, now, 60000U);
            c.ack(n, now, now, 100U * kMs);
            ++n;
        };
        step(4U * kSecond);
        CHECK(c->window() == (fast ? 58849U : 58864U));
        for (u64 i = 1U; i <= 300U; ++i)
        {
            step(4U * kSecond + i * 10U * kMs);
        }
        CHECK(c->window() == (fast ? 71053U : 82156U));
        CHECK(c->state().reductions == 2U);
    }
}

TEST_CASE("congestion: an idle period does not count toward CUBIC's curve", "[net][net-path][congestion]")
{
    u64 windows[2] = {};
    for (u64 idle = 0U; idle < 2U; ++idle)
    {
        CongestionState seed;
        seed.window = 120000U;
        Controller cubic(policy_of(CongestionAlgorithm::Cubic), kMss, &seed);
        cubic->on_lost(packet(0U, 0U), 2U * kSecond);
        cubic->on_limited(CongestionHold::Window, 3U * kSecond);
        cubic.send(1U, 1U, 3U * kSecond, 60000U);
        cubic.ack(1U, 3U * kSecond, 3U * kSecond, 100U * kMs); // the epoch starts
        // Idle: the next packet leaves with nothing in flight 10 s later, and the curve's time stands still for it.
        const u64 gap = (idle == 1U) ? 10U * kSecond : 0U;
        cubic->on_limited(CongestionHold::Window, 3U * kSecond + gap);
        cubic->on_sent(packet(2U, 3U * kSecond + gap), (idle == 1U) ? kMss : 60000U, 3U * kSecond + gap);
        cubic.ack(2U, 3U * kSecond + gap, 4U * kSecond + gap, 100U * kMs);
        windows[idle] = cubic->window();
    }
    CHECK(windows[0] == windows[1]);
}

TEST_CASE("congestion: on a path that drops datagrams at random NewReno and CUBIC hold the AIMD response function, "
          "a reduction for each loss outside a recovery period",
          "[net][net-path][congestion]")
{
    // One datagram in 1/p lost at random on a 20 ms path far under its link's rate (no queue). An AIMD sender that adds
    // alpha datagrams a round trip and keeps beta of its window averages sqrt(alpha (1 + beta) / (2 (1 - beta) p))
    // datagrams a round trip: sqrt(3 / (2p)) for NewReno (1 and 1/2) and for CUBIC's Reno-friendly estimate (9/17 and
    // 7/10, RFC 9438 section 4.3), which leads its curve here, where the next loss comes long before the curve's K.
    // Random rather than periodic losses, and CUBIC's alpha of 1 past the window before its last reduction, raise the
    // mean a little: over ten loss patterns at each p, HEAD (08aae8bb) read 0.95 to 1.08 of it for NewReno and 1.04 to
    // 1.18 for CUBIC. The bounds come from the mechanism, HEAD's spread inside them: above 1.3 a sender reduces too
    // little (beta 7/10 with alpha 1 reads sqrt(1.7 / 0.6 / 1.5), 1.37), under 0.85 it loses rate that no loss explains
    // (CUBIC on its curve alone reads under 0.3). A loss of a packet sent before the last reduction began falls in its
    // recovery period (about 1.22 sqrt(p) of them); every other loss is one reduction. 300 loss events a run, the first
    // two patterns.
    constexpr u64 gigabit = 125000000U;
    constexpr double round_trip_s = 0.02;
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const u32 permille : {1U, 2U, 5U, 10U})
        {
            const double p = permille / 1000.0;
            const double datagrams_per_s = std::sqrt(1.5 / p) / round_trip_s;
            const u64 span = static_cast<u64>(300.0 / (p * datagrams_per_s) * 1e9);
            for (const u64 seed : {u64{0x853C49E6748FEA9BU}, u64{0x2373C39FF3DA66B0U}})
            {
                INFO("algorithm " << static_cast<int>(algorithm) << ", loss " << permille << " per mille, seed "
                                  << seed);
                crd::net::testing::Flow flow(policy_of(algorithm, true), gigabit, 10U * kMs, 4U << 20U);
                flow.set_seed(seed);
                flow.set_loss(permille);
                flow.run(5U * kSecond);
                const u64 acked = flow.acked_bytes;
                const u64 lost = flow.lost_bytes;
                const u64 reductions = flow.ctl->state().reductions;
                const u64 fresh = flow.fresh_losses;
                flow.run(5U * kSecond + span);
                const double ratio = static_cast<double>(flow.acked_bytes - acked) / static_cast<double>(kMss) /
                                     (datagrams_per_s * static_cast<double>(span) / 1e9);
                CHECK(ratio >= 0.85);
                CHECK(ratio <= 1.3);
                CHECK(flow.ctl->state().reductions - reductions == flow.fresh_losses - fresh);
                CHECK(flow.fresh_losses - fresh < (flow.lost_bytes - lost) / kMss); // some fell in a recovery period
                CHECK(flow.max_queue + kMss <= 4U << 20U); // the queue never overflowed: every loss was random
            }
        }
    }
}

TEST_CASE("congestion: a period whose every loss proved spurious is undone, and nothing else is",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        Controller ctl(policy_of(algorithm));
        ctl.send(0U, 9U, 0U);
        for (u64 n = 0U; n <= 4U; ++n)
        {
            ctl.ack(n, 0U, 100U * kMs, 100U * kMs);
        }
        const CongestionState before = ctl->state();
        CHECK(before.window == 18000U);
        ctl->on_lost(packet(5U, 0U), 200U * kMs);
        ctl->on_lost(packet(6U, 0U), 200U * kMs);
        CHECK(ctl->window() < 18000U);
        ctl->on_spurious(packet(5U, 0U), 200U * kMs, 210U * kMs);
        CHECK(ctl->window() < 18000U); // one of the two
        ctl->on_spurious(packet(6U, 0U), 200U * kMs, 211U * kMs);
        CHECK(ctl->window() == 18000U);
        CHECK(ctl->state().slow_start_threshold == kCongestionMaxWindow);
        CHECK(ctl->state().phase == CongestionPhase::SlowStart);
        CHECK(ctl->state().recovery_start_ns == kNeverNs);
        CHECK(ctl->state().undone == 1U);
        CHECK(ctl->state().reductions == 1U);

        // A later period: a spurious loss of the earlier one changes nothing.
        ctl->on_lost(packet(7U, 0U), 300U * kMs);
        const u64 reduced = ctl->window();
        CHECK(reduced < 18000U);
        ctl->on_spurious(packet(5U, 0U), 200U * kMs, 310U * kMs);
        CHECK(ctl->window() == reduced);
        // Persistent congestion is never undone.
        ctl->on_persistent_congestion(300U * kMs);
        ctl->on_spurious(packet(7U, 0U), 300U * kMs, 320U * kMs);
        CHECK(ctl->window() == 2U * kMss);

        // An ECN mark is a congestion event no acknowledgement undoes.
        Controller marked(policy_of(algorithm));
        marked.send(0U, 9U, 0U);
        marked->on_ecn(9U, 0U, 0U, 100U * kMs); // marked packets without CE: no signal
        CHECK(marked->window() == 12000U);
        marked->on_ecn(9U, 1U, 0U, 100U * kMs);
        CHECK(marked->window() < 12000U);
        CHECK(marked->state().reductions == 1U);
        marked->on_lost(packet(1U, 0U), 110U * kMs); // inside the mark's period: no second reduction
        CHECK(marked->state().reductions == 1U);
        marked->on_spurious(packet(1U, 0U), 110U * kMs, 120U * kMs);
        CHECK(marked->window() < 12000U);
        CHECK(marked->state().undone == 0U);
    }
}

TEST_CASE("congestion: a live swap carries the window, threshold and recovery period; a reset starts over",
          "[net][net-path][congestion]")
{
    CongestionState held;
    {
        Controller cubic(policy_of(CongestionAlgorithm::Cubic));
        cubic.send(0U, 9U, 0U);
        for (u64 n = 0U; n <= 9U; ++n)
        {
            cubic.ack(n, 0U, 100U * kMs, 100U * kMs);
        }
        cubic->on_lost(packet(10U, 50U * kMs), 200U * kMs);
        held = cubic->state();
        CHECK(held.window == 16800U);
        CHECK(held.phase == CongestionPhase::Recovery);
    }
    Controller reno(policy_of(CongestionAlgorithm::NewReno), kMss, &held);
    CHECK(reno->algorithm() == CongestionAlgorithm::NewReno);
    CHECK(reno->window() == held.window);
    CHECK(reno->state().slow_start_threshold == held.slow_start_threshold);
    CHECK(reno->state().recovery_start_ns == 200U * kMs);
    CHECK(reno->state().phase == CongestionPhase::Recovery);
    CHECK(reno->state().reductions == 1U);
    // Still in the period: a packet sent before it grows nothing and its loss reduces nothing.
    reno->on_limited(CongestionHold::Window, 210U * kMs);
    reno.ack(11U, 150U * kMs, 210U * kMs, 100U * kMs);
    reno->on_lost(packet(12U, 150U * kMs), 210U * kMs);
    CHECK(reno->window() == held.window);
    CHECK(reno->state().reductions == 1U);

    // Seeds are held to the bounds.
    CongestionState tiny;
    tiny.window = 1U;
    CHECK(Controller(CongestionPolicy{}, kMss, &tiny)->window() == 2U * kMss);
    CongestionState vast;
    vast.window = kCongestionMaxWindow * 2U;
    CHECK(Controller(CongestionPolicy{}, kMss, &vast)->window() == kCongestionMaxWindow);

    reno->reset(300U * kMs);
    CHECK(reno->window() == 12000U);
    CHECK(reno->state().phase == CongestionPhase::SlowStart);
    CHECK(reno->state().recovery_start_ns == kNeverNs);
    CHECK(reno->state().slow_start_threshold == kCongestionMaxWindow);
}

TEST_CASE("pacer: credit accrues exactly at the rate up to the burst, a packet may run it into debt, and without a "
          "release quantum (version 8) the release time pays it",
          "[net][net-path][congestion]")
{
    static constexpr u64 kRate = 1200000U; // 1200 bytes a millisecond
    static constexpr u64 kBurst = 12000U;
    Pacer pacer;
    CHECK(pacer.release_ns(0U, kRate, kBurst, 0U) == 0U);
    CHECK(pacer.credit(0U, kRate, kBurst) == static_cast<crd::i64>(kBurst));
    for (u32 i = 0U; i < 10U; ++i)
    {
        CHECK(pacer.release_ns(0U, kRate, kBurst, 0U) == 0U);
        pacer.on_sent(kMss, 0U, kRate, kBurst);
    }
    CHECK(pacer.credit(0U, kRate, kBurst) == 0);
    CHECK(pacer.release_ns(0U, kRate, kBurst, 0U) == 1U); // the first nanosecond of credit
    pacer.on_sent(kMss, 1U, kRate, kBurst);
    // 1200 bytes less 1.2 milli-bytes of debt: paid 999999 ns later, positive the nanosecond after.
    CHECK(pacer.release_ns(1U, kRate, kBurst, 0U) == 1000001U);
    CHECK(pacer.release_ns(999999U, kRate, kBurst, 0U) == 1000001U);
    CHECK(pacer.release_ns(1000001U, kRate, kBurst, 0U) == 1000001U);
    CHECK(pacer.credit(1000002U, kRate, kBurst) == 0); // 0.0024 bytes
    // Debt stops at the burst, so a run of probes cannot hold data back for long.
    for (u32 i = 0U; i < 100U; ++i)
    {
        pacer.on_sent(kMss, 2000000U, kRate, kBurst);
    }
    CHECK(pacer.credit(2000000U, kRate, kBurst) == -static_cast<crd::i64>(kBurst));
    CHECK(pacer.release_ns(2000000U, kRate, kBurst, 0U) == 2000000U + 10000001U);
    // A long idle refills the burst and no more, however long.
    CHECK(pacer.credit(2000000U + 3600U * kSecond, kRate, kBurst) == static_cast<crd::i64>(kBurst));
    CHECK(pacer.credit(~u64{0} - 1U, kRate, kBurst) == static_cast<crd::i64>(kBurst));
    // Unpaced: always now, and the burst is whole when pacing starts again.
    CHECK(pacer.release_ns(2000000U, 0U, kBurst, 0U) == 2000000U);
    pacer.on_sent(kMss, 2000000U, 0U, kBurst);
    CHECK(pacer.credit(2000000U, kRate, kBurst) == static_cast<crd::i64>(kBurst));
    // A smaller burst caps credit already held.
    pacer.on_sent(kMss, 2000000U, kRate, kBurst);
    CHECK(pacer.credit(2000000U, kRate, kBurst) == static_cast<crd::i64>(kBurst - kMss));
    CHECK(pacer.credit(2000000U, kRate, 2400U) == 2400);
}

TEST_CASE("pacer: a pacer that ran out releases again at its release quantum, at most half its burst, a train runs at "
          "that instant while credit lasts, credit a send left over goes at once, and a wake up to half a burst late "
          "loses no rate",
          "[net][net-path][congestion]")
{
    static constexpr u64 kRate = 1200000U; // 1200 bytes a millisecond
    static constexpr u64 kBurst = 12000U;
    static constexpr u64 kQuantum = kBurst / 2U;
    Pacer pacer;
    for (u32 i = 0U; i < 10U; ++i)
    {
        REQUIRE(pacer.release_ns(0U, kRate, kBurst, kQuantum) == 0U);
        pacer.on_sent(kMss, 0U, kRate, kBurst);
    }
    // Run out at 0: positive after a nanosecond, released at 6000 bytes of credit, 5 ms later (an ACK that wakes the
    // host between does not release it).
    CHECK(pacer.release_ns(0U, kRate, kBurst, kQuantum) == 5000000U);
    CHECK(pacer.release_ns(2000000U, kRate, kBurst, kQuantum) == 5000000U);
    CHECK(pacer.release_ns(4999999U, kRate, kBurst, kQuantum) == 5000000U);
    CHECK(pacer.release_ns(0U, kRate, kBurst, 0U) == 1U);
    // A quantum past half the burst waits for half the burst; a smaller one for itself.
    CHECK(pacer.release_ns(0U, kRate, kBurst, 3U * kBurst) == 5000000U);
    CHECK(pacer.release_ns(0U, kRate, kBurst, 2400U) == 2000000U);
    // The train at 5 ms: five datagrams, the last of which runs the credit out again.
    u32 train = 0U;
    while (pacer.release_ns(5000000U, kRate, kBurst, kQuantum) == 5000000U)
    {
        pacer.on_sent(kMss, 5000000U, kRate, kBurst);
        ++train;
    }
    CHECK(train == 5U);
    CHECK(pacer.train(5000000U) == 5U * kMss);
    CHECK(pacer.release_ns(5000001U, kRate, kBurst, kQuantum) == 10000000U);
    // Credit a send left over (the application wrote no more) goes at once when more comes.
    pacer.on_sent(kMss, 12000000U, kRate, kBurst); // 7200 bytes of credit, 6000 left
    CHECK(pacer.release_ns(12000010U, kRate, kBurst, kQuantum) == 12000010U);
    // An unpaced send forgets the debt: the burst is whole when pacing starts again.
    for (u32 i = 0U; i < 10U; ++i)
    {
        pacer.on_sent(kMss, 13000000U, kRate, kBurst);
    }
    REQUIRE(pacer.release_ns(13000000U, kRate, kBurst, kQuantum) > 13000000U);
    pacer.on_sent(kMss, 13000000U, 0U, kBurst);
    CHECK(pacer.release_ns(13000000U, kRate, kBurst, kQuantum) == 13000000U);

    // A host whose waits end `late` after the release time and that sends a train each wake, for a second: what the
    // quantum leaves under the burst's cap absorbs a wake up to 5 ms late, so the rate holds; 6 ms late loses rate.
    struct Run
    {
        u64 bytes;
        u64 trains;
    };
    const auto run = [](u64 release_quantum, u64 late_ns, u64 wake_ns)
    {
        Pacer paced;
        Run out{0U, 0U};
        u64 now = 0U;
        while (now < kSecond)
        {
            const u64 release = paced.release_ns(now, kRate, kBurst, release_quantum);
            if (release > now)
            {
                // The host wakes at its timer (`late` after the release) or at its next wake-up `wake_ns` from now.
                const u64 timer = release + late_ns;
                now = (wake_ns != 0U && now + wake_ns < timer) ? now + wake_ns : timer;
                continue;
            }
            out.trains += (paced.train(now) == 0U) ? 1U : 0U;
            paced.on_sent(kMss, now, kRate, kBurst);
            out.bytes += kMss;
        }
        return out;
    };
    for (const u64 late : {u64{0}, u64{100000}, kMs, 5U * kMs})
    {
        INFO("late " << late);
        const Run held = run(kQuantum, late, 0U);
        CHECK(held.bytes >= kRate);
        CHECK(held.bytes <= kRate + 2U * kBurst);
    }
    CHECK(run(kQuantum, 6U * kMs, 0U).bytes < kRate);
    // A host that ACKs wake every 10 us sends trains of five datagrams, where a quantum of 0 sends one a wake.
    const Run fine = run(kQuantum, 0U, 10000U);
    const Run single = run(0U, 0U, 10000U);
    CHECK(fine.bytes >= kRate);
    CHECK(single.bytes >= kRate);
    CHECK(fine.bytes / kMss >= 5U * (fine.trains - 2U));
    CHECK(single.trains * kMss >= single.bytes - kBurst);
}

TEST_CASE("congestion: the release quantum is the train length proven past the initial window, from version 9 and "
          "only for NewReno and CUBIC, so an exact-timer host keeps its single datagrams and a coarse one its trains",
          "[net][net-path][congestion]")
{
    CongestionState grown;
    grown.window = 4000000U;
    grown.limited = true;
    grown.train_cap = 65536U;
    const u64 proven = 54U * kMss; // the whole datagrams of 64 KiB
    const QuicRtt fast = rtt_of(kMs, kMs);
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const CongestionPolicy policy = policy_of(algorithm);
        CHECK(Controller(policy)->release_quantum(fast) == 0U); // the initial window proves nothing past itself
        const Controller c(policy, kMss, &grown);
        CHECK(c->release_quantum(fast) == proven - congestion_initial_window(policy, kMss));
        CongestionPolicy version8 = policy;
        version8.version = 8U;
        CHECK(Controller(version8, kMss, &grown)->release_quantum(fast) == 0U);

        // The same proven cap at a slow rate (a 12 KB window over 100 ms) holds a sender that ran out for a
        // millisecond of its rate, not for the proven train's bytes: the release comes at most 1 ms after a quantum
        // of 0 would release it.
        CongestionState slowed = grown;
        slowed.window = 12000U;
        const Controller slow(policy, kMss, &slowed);
        const QuicRtt far = rtt_of(100U * kMs, 100U * kMs);
        const u64 rate = slow->pacing_rate(far);
        const u64 burst = slow->burst(far);
        const u64 quantum = slow->release_quantum(far);
        CHECK(quantum > 0U);
        CHECK(quantum <= rate / 1000U);
        Pacer pacer;
        while (pacer.release_ns(0U, rate, burst, quantum) == 0U)
        {
            pacer.on_sent(kMss, 0U, rate, burst);
        }
        const u64 unheld = pacer.release_ns(0U, rate, burst, 0U);
        const u64 held = pacer.release_ns(0U, rate, burst, quantum);
        CHECK(held > unheld);
        CHECK(held <= unheld + kMs);

        c->reset(kSecond);
        CHECK(c->release_quantum(fast) == 0U);
    }
    // No train cap: BBR's send quantum and Prague's 250 us bound their bursts (SCReAM and GCC keep the default 0).
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Bbr, CongestionAlgorithm::Prague})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        CHECK(Controller(policy_of(algorithm), kMss, &grown)->release_quantum(fast) == 0U);
    }

    // Over 1 Gbit/s and 20 ms with a BDP queue: an exact timer's sends prove no train past the initial window, so
    // its pacer releases each datagram as before; a host that wakes once a millisecond proves its turn's trains.
    const auto quantum_after = [](u64 turn_ns)
    {
        crd::net::testing::Flow flow(policy_of(CongestionAlgorithm::Cubic, true), 125000000U, 10U * kMs, 2500000U);
        flow.set_turn(turn_ns);
        flow.run(kSecond);
        return flow.ctl->release_quantum(flow.rtt);
    };
    CHECK(quantum_after(0U) == 0U);
    CHECK(quantum_after(kMs) > 0U);
}

TEST_CASE("congestion: under coarse host turns the train cap meets the initial window's burst on a shallow queue and "
          "fills the link of a deep one",
          "[net][net-path][congestion]")
{
    // A sender woken once a turn (an event loop on a coarse timer) bursts at most the burst a turn. Version 7's,
    // the initial window, fills 12000 bytes a turn whatever the path: 38% of 1 Gbit/s at 250 us turns. A shallow
    // queue (12000 bytes) takes no longer train, so version 8 must lose nothing to it: the probe that finds that out
    // costs a few datagrams and no congestion event. A deeper one takes trains the link drains in a turn.
    struct Path
    {
        u64 rate;
        u64 turn_ns;
        u64 queue;
        u64 one_way_ns;
        u32 loss;
    };
    struct Run
    {
        u64 acked = 0U;
        u64 dropped = 0U;
        u64 reductions = 0U;
    };
    const auto run = [](CongestionAlgorithm algorithm, u32 version, const Path& path)
    {
        CongestionPolicy policy = policy_of(algorithm, true);
        policy.version = version;
        crd::net::testing::Flow flow(policy, path.rate, path.one_way_ns, path.queue);
        flow.set_turn(path.turn_ns);
        flow.set_loss(path.loss);
        flow.run(5U * kSecond);
        return Run{flow.acked_bytes, flow.dropped, flow.ctl->state().reductions};
    };
    constexpr u64 gigabit = 125000000U;
    constexpr u64 hundred_megabit = 12500000U;
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const Path shallows[] = {{gigabit, 250000U, 12000U, kMs, 0U},
                                 {gigabit, 250000U, 12000U, 10U * kMs, 0U},
                                 {gigabit, kMs, 12000U, kMs, 0U},
                                 {hundred_megabit, kMs, 12000U, kMs, 0U},
                                 {hundred_megabit, kMs, 12000U, 10U * kMs, 0U}};
        for (const Path& shallow : shallows)
        {
            INFO("rate " << shallow.rate << " turn " << shallow.turn_ns << " one way " << shallow.one_way_ns);
            const Run seven = run(algorithm, 7U, shallow);
            const Run eight = run(algorithm, 8U, shallow);
            CHECK(seven.dropped == 0U);
            CHECK(seven.reductions == 0U);
            CHECK(eight.reductions == 0U);
            CHECK(eight.dropped <= 16U);
            CHECK(eight.acked + eight.dropped * kMss >= seven.acked); // all but the probes' datagrams
        }
        // Deeper queues: 2.6, 2.5 and 5.4 times version 7's at 1 Gbit/s; at 100 Mbit/s, where 12000 bytes a turn
        // were 96% of the link, the link. On the deepest at 20 ms the recovery periods burst the proven length: the
        // initial window's 12000 bytes a turn held each period to 38% of the link.
        const Path deep[] = {{gigabit, 250000U, 32768U, kMs, 0U},
                             {gigabit, 250000U, 65536U, 10U * kMs, 0U},
                             {gigabit, kMs, 65536U, kMs, 0U},
                             {hundred_megabit, kMs, 65536U, kMs, 0U},
                             {gigabit, 250000U, 262144U, 10U * kMs, 0U}};
        const u64 times[] = {25U, 25U, 50U, 10U, 24U}; // tenths
        for (usize index = 0U; index < 5U; ++index)
        {
            INFO("deep path " << index);
            const Run seven = run(algorithm, 7U, deep[index]);
            const Run eight = run(algorithm, 8U, deep[index]);
            CHECK(eight.acked * 10U >= seven.acked * times[index]);
            CHECK(eight.acked >= seven.acked);
        }
        // Version 7's 12000 bytes a 1 ms turn are 96 Mbit/s: just under a 100 Mbit/s link it never fills the queue
        // and loses nothing, a rate cap rather than its controller. Under the cap (80 and 90 Mbit/s) both versions
        // fill the queue and get the same; on the 100 Mbit/s link version 8 gets what both get with exact timers.
        for (const u64 rate : {10000000U, 11250000U})
        {
            const Path under{rate, kMs, 32768U, 10U * kMs, 0U};
            INFO("rate " << rate);
            CHECK(run(algorithm, 8U, under).acked * 1000U >= run(algorithm, 7U, under).acked * 995U);
        }
        const Path capped{hundred_megabit, kMs, 32768U, 10U * kMs, 0U};
        const Path exact{hundred_megabit, 0U, 32768U, 10U * kMs, 0U};
        CHECK(run(algorithm, 8U, capped).acked * 100U >= run(algorithm, 7U, exact).acked * 99U);
        CHECK(run(algorithm, 8U, exact).acked >= run(algorithm, 7U, exact).acked);

        // Random loss (0.1%) teaches the cap nothing it keeps: no worse than version 7.
        const Path lossy{gigabit, 250000U, 32768U, kMs, 1U};
        CHECK(run(algorithm, 8U, lossy).acked >= run(algorithm, 7U, lossy).acked);

        // Beside a version 7 flow on a deep queue's link, a version 8 one takes the capacity the other's pacer leaves
        // and none of what it gets.
        for (const u32 version : {7U, 8U})
        {
            INFO("beside version " << version);
            crd::net::testing::Link link{gigabit, 65536U};
            CongestionPolicy seven = policy_of(algorithm, true);
            seven.version = 7U;
            CongestionPolicy other = policy_of(algorithm, true);
            other.version = version;
            crd::net::testing::Flow old(seven, link, kMs, 7U);
            crd::net::testing::Flow next(other, link, kMs, 11U);
            old.set_turn(250000U);
            next.set_turn(250000U);
            crd::net::testing::run_flows({&old, &next}, 5U * kSecond, [] {});
            CHECK(old.acked_bytes == 239640000U); // its 12000 bytes a turn
            CHECK(old.dropped == 0U);
            CHECK(next.acked_bytes >= old.acked_bytes);
        }
    }
}

TEST_CASE("congestion: a host's turn is the shortest gap of its last eight paced send instants, and only the pacer's "
          "holds count",
          "[net][net-path][congestion]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const Controller c(policy_of(algorithm), kMss);
        u64 now = kSecond;
        u64 number = 0U;
        // Each instant: the pacer (or the window, when `paced` is false) held the flight for `gap_ns`, then a train
        // of two leaves.
        const auto instant = [&](u64 gap_ns, bool paced)
        {
            c->on_limited(paced ? CongestionHold::Pacer : CongestionHold::Window, now);
            now += gap_ns;
            CongestionPacket first;
            first.bytes = kMss;
            first.number = number++;
            first.sent_ns = now;
            first.space = QuicSpace::Application;
            CongestionPacket second = first;
            second.number = number++;
            second.train = kMss;
            c->on_sent(first, 200000U, now);
            c->on_sent(second, 201200U, now);
        };
        instant(0U, true);
        for (u32 i = 0U; i < 7U; ++i)
        {
            instant(kMs, true);
        }
        CHECK(c->state().host_turn_ns == 0U); // seven gaps: none measured yet
        instant(kMs, true);
        CHECK(c->state().host_turn_ns == kMs);
        // A stall among them, and gaps the window held (a window-limited host sends when ACKs open it), teach nothing.
        instant(50U * kMs, true);
        for (u32 i = 0U; i < 4U; ++i)
        {
            instant(20U * kMs, false);
            instant(kMs, true);
        }
        instant(3U * kMs, true);
        instant(2U * kMs, true);
        CHECK(c->state().host_turn_ns == kMs); // seven gaps of the next eight
        instant(2U * kMs, true);
        CHECK(c->state().host_turn_ns == kMs);
        // A host that turns finer is followed within eight gaps.
        for (u32 i = 0U; i < 8U; ++i)
        {
            instant(10000U, true);
        }
        CHECK(c->state().host_turn_ns == 10000U);
        // A timely host whose flight the window holds, its ACKs a millisecond apart, sends that far apart too: that
        // is no turn, over two blocks of eight gaps.
        for (u32 i = 0U; i < 16U; ++i)
        {
            instant(kMs, false);
        }
        CHECK(c->state().host_turn_ns == 10000U);
        for (u32 i = 0U; i < 8U; ++i)
        {
            instant(kMs, true);
        }
        REQUIRE(c->state().host_turn_ns == kMs);
        // A 1 kHz host whose turns jitter around the millisecond measures its shortest, under the millisecond that
        // multi-train turns need (turn_most): it keeps one train a turn.
        for (u32 i = 0U; i < 8U; ++i)
        {
            instant((i % 2U == 0U) ? 950000U : 1050000U, true);
        }
        CHECK(c->state().host_turn_ns == 950000U);
        // One that turns finer while the window holds its flight and the pacer never does is followed too: its ACK
        // frames come 20 us apart, where a coarse host reads all of a turn's at that turn.
        for (u32 i = 0U; i < 10U; ++i)
        {
            now += (i == 4U) ? 0U : 20000U;
            c.ack(i, kSecond, now, 2U * kMs, 2U * kMs);
        }
        CHECK(c->state().host_turn_ns == 20000U);
        // A live swap keeps the host's turn, to Prague from version 10 too; a policy before version 8, or a Prague
        // before version 10, measures none.
        CongestionState held = c->state();
        CHECK(Controller(policy_of(algorithm == CongestionAlgorithm::Cubic ? CongestionAlgorithm::NewReno
                                                                           : CongestionAlgorithm::Cubic),
                         kMss, &held)
                  ->state()
                  .host_turn_ns == 20000U);
        CongestionPolicy seven = policy_of(algorithm);
        seven.version = 7U;
        CHECK(Controller(seven, kMss, &held)->state().host_turn_ns == 0U);
        CHECK(Controller(policy_of(CongestionAlgorithm::Prague), kMss, &held)->state().host_turn_ns == 20000U);
        CongestionPolicy prague_nine = policy_of(CongestionAlgorithm::Prague);
        prague_nine.version = 9U;
        CHECK(Controller(prague_nine, kMss, &held)->state().host_turn_ns == 0U);
    }
}

TEST_CASE("congestion: from version 10 Prague's burst covers a coarse host's turn within the train cap, and a finer "
          "host's stays 250 us",
          "[net][net-path][congestion][prague]")
{
    // Section 2.5.2 holds a burst to 250 us of queue at the bottleneck. A host woken once a millisecond paces no finer:
    // held to 250 us a turn, it sends a quarter of its rate a turn, and every rate that fills the link queues a turn's
    // bytes there whatever the burst. Through a 1 ms L4S step a Prague of version 9 fills 45% of 1 Gbit/s and 89% of
    // 100 Mbit/s with deeper queues than version 10's 98% and 99%. Through a drop-tail queue it is Reno, and version
    // 10 does as NewReno does: the train cap keeps a shallow queue's losses, and a deep queue's are the sawtooth of a
    // full link (600 drops and 5 reductions at 1 Gbit/s and 256 KiB, NewReno's 606 and 10, where version 9 dropped 398
    // filling 66%; a 60 Hz frame fills 92% of 100 Mbit/s where version 9 filled 34%). Every host finer than a send
    // quantum keeps version 9's sends exactly.
    struct Path
    {
        u64 rate;
        u64 turn_ns;
        u64 queue;
        u64 step; // the L4S step (Link::ce_queue), 0 for a drop-tail queue and no ECN
    };
    struct Run
    {
        u64 acked = 0U;
        u64 dropped = 0U;
        u64 marked = 0U;
        u64 max_queue = 0U;
        u64 reductions = 0U;
        u64 turn_ns = 0U;
        u64 train_cap = 0U;
        u64 quantum = 0U; // the release quantum
    };
    const auto run = [](u32 version, const Path& path, CongestionAlgorithm algorithm)
    {
        CongestionPolicy policy = policy_of(algorithm, true);
        policy.version = version;
        crd::net::testing::Flow flow(policy, path.rate, kMs, path.queue);
        flow.set_ce_queue(path.step);
        flow.set_turn(path.turn_ns);
        flow.run(5U * kSecond);
        const CongestionState state = flow.ctl->state();
        return Run{flow.acked_bytes, flow.dropped,       flow.marked,     flow.max_queue,
                   state.reductions, state.host_turn_ns, state.train_cap, flow.ctl->release_quantum(flow.rtt)};
    };
    constexpr u64 gigabit = 125000000U;
    constexpr u64 hundred_megabit = 12500000U;
    const Path paths[] = {{gigabit, kMs, 12000U, 0U},
                          {gigabit, kMs, 32768U, 0U},
                          {gigabit, kMs, 262144U, 0U},
                          {hundred_megabit, kMs, 12000U, 0U},
                          {hundred_megabit, kMs, 131072U, 0U},
                          {hundred_megabit, 16666667U, 524288U, 0U},
                          {gigabit, kMs, 774272U, 0U},
                          {gigabit, kMs, 500000U, 125000U},
                          {hundred_megabit, kMs, 50000U, 12500U},
                          {gigabit, 0U, 262144U, 0U},
                          {gigabit, 250000U, 262144U, 0U},
                          {gigabit, 0U, 500000U, 125000U},
                          {gigabit, 250000U, 500000U, 125000U}};
    bool any_quantum = false;
    for (const Path& path : paths)
    {
        const Run nine = run(9U, path, CongestionAlgorithm::Prague);
        const Run ten = run(10U, path, CongestionAlgorithm::Prague);
        const u64 basis = path.rate * 5U;
        INFO("rate " << path.rate << ", turn " << path.turn_ns << ", queue " << path.queue << ", step " << path.step
                     << ": version 9 " << nine.acked * 10000U / basis << " (" << nine.dropped << " dropped, "
                     << nine.max_queue << " queued), version 10 " << ten.acked * 10000U / basis << " (" << ten.dropped
                     << " dropped, " << ten.max_queue << " queued, " << ten.reductions << " reductions)");
        CHECK(nine.turn_ns == 0U);
        CHECK(nine.train_cap == 0U);
        CHECK(nine.quantum == 0U);
        if (path.turn_ns < kMs)
        {
            CHECK(ten.turn_ns < kCongestionSendQuantumNs); // exact timers: the shortest gap between ACK frames
            CHECK(ten.train_cap == 0U);
            CHECK(ten.quantum == 0U);
            CHECK(ten.acked == nine.acked);
            CHECK(ten.dropped == nine.dropped);
            CHECK(ten.marked == nine.marked);
            CHECK(ten.max_queue == nine.max_queue);
            CHECK(ten.reductions == nine.reductions);
            continue;
        }
        CHECK(ten.turn_ns == path.turn_ns);
        CHECK(ten.train_cap != 0U);
        // The release quantum: the proven train past the initial window, which no cap exceeds.
        CHECK(ten.quantum < ten.train_cap);
        any_quantum = any_quantum || ten.quantum != 0U;
        if (path.step != 0U)
        {
            CHECK(ten.dropped == 0U);
            CHECK(ten.marked > 0U);
            CHECK(ten.acked * 100U >= basis * 97U);
            CHECK(ten.max_queue <= nine.max_queue);
            continue;
        }
        // Classic: NewReno's share of the link, and its losses with at most an initial window's datagrams more.
        const Run reno = run(10U, path, CongestionAlgorithm::NewReno);
        INFO("NewReno " << reno.acked * 10000U / basis << " (" << reno.dropped << " dropped)");
        CHECK(ten.acked * 100U >= reno.acked * 99U);
        CHECK(ten.acked >= nine.acked * 99U / 100U);
        CHECK(ten.dropped <= reno.dropped + 10U);
    }
    CHECK(any_quantum);
}

TEST_CASE("congestion: a sender whose data ran out under half its window fills a coarse host's link once a bulk "
          "transfer follows",
          "[net][net-path][congestion]")
{
    // A short exchange (four initial windows) leaves the window unvalidated (RFC 7661's non-validated phase); the bulk
    // transfer after it reaches half the window in its first flights and grows on as the host-turn case's rows do: a
    // 60 Hz game over 100 Mbit/s and 2 ms, and a 1 ms host over 1 Gbit/s and 2 ms.
    struct Path
    {
        u64 rate;
        u64 turn_ns;
        u64 queue;
        u64 percent; // of the link at least, over the bulk transfer's 10 s
    };
    const Path paths[] = {{12500000U, 16666667U, 524288U, 90U}, {125000000U, kMs, 262144U, 90U}};
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const Path& path : paths)
        {
            INFO("algorithm " << static_cast<int>(algorithm) << " rate " << path.rate << " turn " << path.turn_ns);
            crd::net::testing::Flow flow(policy_of(algorithm, true), path.rate, kMs, path.queue);
            flow.set_turn(path.turn_ns);
            flow.set_data(4U * 12000U);
            flow.run(kSecond);
            REQUIRE(flow.acked_bytes == 4U * 12000U);
            flow.set_data(crd::net::testing::kInfiniteData);
            flow.run(11U * kSecond);
            const u64 bulk = flow.acked_bytes - 4U * 12000U;
            INFO("bulk " << bulk << " window " << flow.ctl->window());
            CHECK(bulk * 100U >= path.rate * 10U * path.percent);
        }
    }
}

TEST_CASE("congestion: a host's turn is coarse from version 11 where its whole datagrams at the rate pass one train, "
          "before it from a send quantum",
          "[net][net-path][congestion]")
{
    // One train is 54 datagrams of 1200 bytes (64,800 bytes). Version 10 read only the turn, so a host on a 1 ms timer
    // that measured 996.6 us sent one train a turn; version 11 reads the turn's whole datagrams at the rate, so an
    // exact-timer host (its turn its pacer's release gap, a train at most) stays fine at any rate.
    CongestionPolicy eleven;
    eleven.version = 11U;
    CongestionPolicy ten;
    ten.version = 10U;
    constexpr u64 train = 54U * kMss;
    constexpr u64 half = 500000U;
    // The rate that carries `bytes` a half millisecond.
    const auto rate_for = [](u64 bytes)
    {
        return bytes * kNanosPerSecond / half;
    };
    for (const CongestionPolicy& policy : {ten, eleven})
    {
        INFO("version " << policy.version);
        CHECK_FALSE(congestion_turn_coarse(policy, 0U, ~u64{0}, kMss)); // no turn measured
        CHECK(congestion_turn_coarse(policy, kMs, 1U, kMss));           // a quantum or longer, at any rate
        CHECK(congestion_turn_coarse(policy, 16666667U, 0U, kMss));
        CHECK_FALSE(congestion_turn_coarse(policy, half, rate_for(train), kMss)); // one train exactly
    }
    // Under a quantum version 10 is never coarse, 11 from a datagram past the train: whole datagrams only, and the
    // turn's bytes held to kCongestionMaxWindow where the product passes 64 bits.
    CHECK_FALSE(congestion_turn_coarse(ten, kMs - 1U, ~u64{0}, kMss));
    CHECK_FALSE(congestion_turn_coarse(ten, half, rate_for(train + kMss), kMss));
    CHECK(congestion_turn_coarse(eleven, half, rate_for(train + kMss), kMss));
    CHECK_FALSE(congestion_turn_coarse(eleven, half, rate_for(train + kMss - 1U), kMss));
    CHECK(congestion_turn_coarse(eleven, kMs - 1U, ~u64{0}, kMss));
    CHECK(congestion_turn_coarse(eleven, 996563U, 125000000U, kMss));       // the jittered 1 ms host at 1 Gbit/s
    CHECK_FALSE(congestion_turn_coarse(eleven, 20000U, 2500000000U, kMss)); // 50 KB a 20 us turn at 20 Gbit/s
    // A train is the whole datagrams of the largest IPv4 UDP payload at every datagram size: 44 of 1472 bytes.
    CHECK_FALSE(congestion_turn_coarse(eleven, half, rate_for(44U * 1472U), 1472U));
    CHECK(congestion_turn_coarse(eleven, half, rate_for(45U * 1472U), 1472U));
}

TEST_CASE("congestion: a host that wakes once a turn bursts that turn's whole datagrams past one train where the queue "
          "takes them, and a stall or a timely host keeps one train",
          "[net][net-path][congestion]")
{
    // One train a 1 ms turn is 54 datagrams of 1200 bytes, 518 Mbit/s: 52% of 1 Gbit/s whatever the queue. A deep
    // queue takes a turn's two trains and more; a 64 KiB one (54 datagrams) none past the first, which a probe finds
    // out at the cost of its datagrams and no congestion event. A game that polls the transport once a 60 Hz frame
    // sent 31 Mbit/s, and over a 2 ms path, which its acknowledgements emptied each frame, the initial window a frame.
    constexpr u64 gigabit = 125000000U;
    constexpr u64 hundred_megabit = 12500000U;
    constexpr u64 train = 54U * kMss;
    constexpr u64 frame = 16666667U;
    struct Path
    {
        u64 rate;
        u64 turn_ns;
        u64 queue;
        u64 one_way_ns;
        u64 percent;    // of the link at least
        u64 drops;      // at most
        u64 reductions; // at most
    };
    const Path paths[] = {{gigabit, kMs, 262144U, kMs, 90U, 700U, 20U},
                          {gigabit, kMs, 262144U, 10U * kMs, 85U, 400U, 8U},
                          {gigabit, kMs, 65536U, kMs, 51U, 70U, 0U},
                          {gigabit, kMs, 65536U, 10U * kMs, 50U, 70U, 0U},
                          {hundred_megabit, frame, 524288U, 10U * kMs, 85U, 1000U, 8U},
                          {hundred_megabit, frame, 524288U, kMs, 90U, 1000U, 8U}};
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const Path& path : paths)
        {
            INFO("algorithm " << static_cast<int>(algorithm) << " rate " << path.rate << " turn " << path.turn_ns
                              << " queue " << path.queue << " one way " << path.one_way_ns);
            crd::net::testing::Flow flow(policy_of(algorithm, true), path.rate, path.one_way_ns, path.queue);
            flow.set_turn(path.turn_ns);
            flow.run(10U * kSecond);
            const CongestionState state = flow.ctl->state();
            CHECK(state.host_turn_ns == path.turn_ns);
            CHECK(flow.acked_bytes * 100U >= path.rate * 10U * path.percent);
            CHECK(flow.dropped <= path.drops);
            CHECK(state.reductions <= path.reductions);
            // At least a train a turn, and the cap a turn's whole datagrams at most.
            CHECK(flow.acked_bytes * path.turn_ns >= train * 10U * kSecond * 97U / 100U);
            CHECK(state.train_cap % kMss == 0U);
        }
    }

    // A host whose turn is under a send quantum's millisecond: before version 11 one train a turn, whatever that turn
    // carries at its rate (4.8 trains at 10 Gbit/s); from 11 its turn's whole datagrams, as a coarser host's
    // (512.8 MB in 2 s and no drop against 2,398 MB, 3,012 drops and 14 reductions through a 2 MiB queue).
    for (const u32 version : {10U, 11U})
    {
        CongestionPolicy policy = policy_of(CongestionAlgorithm::Cubic, true);
        policy.version = version;
        crd::net::testing::Flow flow(policy, 10U * gigabit, kMs, 2097152U);
        flow.set_turn(250000U);
        flow.run(2U * kSecond);
        const CongestionState state = flow.ctl->state();
        INFO("version " << version << ": " << flow.acked_bytes << " bytes, " << flow.dropped << " drops, "
                        << state.reductions << " reductions, train cap " << state.train_cap);
        CHECK(state.host_turn_ns == 250000U);
        CHECK((state.train_cap <= train) == (version == 10U));
        CHECK((flow.ctl->burst(flow.rtt) <= train) == (version == 10U));
        // Version 10 fills a fifth of the link (one train every 250 us), 11 nearly all of it.
        CHECK((flow.acked_bytes * 100U >= 10U * gigabit * 2U * 90U) == (version == 11U));
        CHECK(flow.acked_bytes * 100U >= 10U * gigabit * 2U * 19U);
        CHECK(state.reductions <= 20U);
    }

    // A timely host stalled once for 50 ms, and a 1 ms host that turns exact, burst one train at most after.
    for (const u64 stall : {u64{0U}, 50U * kMs})
    {
        INFO("stall " << stall);
        crd::net::testing::Flow flow(policy_of(CongestionAlgorithm::Cubic, true), gigabit, kMs, 262144U);
        flow.set_turn(stall == 0U ? kMs : 0U);
        flow.run(2U * kSecond);
        flow.set_turn(stall);
        flow.run(2U * kSecond + 60U * kMs);
        flow.set_turn(0U);
        flow.run(3U * kSecond);
        const CongestionState state = flow.ctl->state();
        CHECK(state.host_turn_ns < 20000U);
        CHECK(flow.ctl->burst(flow.rtt) <= train);
    }
}

TEST_CASE("congestion: a 1 ms host's NewReno over 1 Gbit/s, 20 ms and a 256 KiB queue keeps an exact-timer host's "
          "share of the link, and version 14 grows its window past twice its flight there",
          "[net][net-path][congestion]")
{
    // NewReno halved under the path's 2.5 MB bandwidth-delay product regains a datagram a round trip, so a sender its
    // window holds keeps about two thirds of the link (the exact-timer host). The 1 ms host's peer is that host on the
    // same path in the same run: it keeps 98% of its share (the standing two-run 2%) and drops no more datagrams, which
    // version 10's one train a turn does not. A window that grows (RFC 9002 section 7.8) only while the largest flight
    // of the two smoothed round trips before reached half of it stays at or under 1024/1024 of twice that flight;
    // version 14's 1 ms host grows a window no flight fills, which carries its halvings (2026-12-06). HEAD (version 14,
    // abbe538d), read before any change: the exact-timer host 813 MB (65%), 2,439 drops, 789/1024; the 1 ms host
    // 1,099 MB (88%), 224 drops, 4,248/1024; version 10's 996.6 us host 633 MB (51%), and version 7's 119 MB.
    struct Run
    {
        u64 acked = 0U;
        u64 dropped = 0U;
        u64 worst = 0U; // the largest window before a growth, in 2^-10 of twice that flight
    };
    const auto run = [](u32 version, u64 turn_ns)
    {
        constexpr u64 buckets = 10U * kSecond / kMs; // the largest flight at an ACK frame, each millisecond
        static u64 flights[buckets];
        CongestionPolicy policy = policy_of(CongestionAlgorithm::NewReno, true);
        policy.version = version;
        crd::net::testing::Flow flow(policy, 125000000U, 10U * kMs, 262144U);
        flow.set_turn(turn_ns);
        Run out;
        u64 window = flow.ctl->window();
        for (u64& flight : flights)
        {
            flight = 0U;
        }
        flow.run(10U * kSecond,
                 [&]
                 {
                     const u64 at = flow.now / kMs;
                     flights[at] = (flow.in_flight > flights[at]) ? flow.in_flight : flights[at];
                     const u64 grown = flow.ctl->window();
                     if (grown > window)
                     {
                         const u64 back = 2U * flow.rtt.smoothed_ns / kMs;
                         u64 most = 0U;
                         for (u64 earlier = (at > back) ? at - back : 0U; earlier <= at; ++earlier)
                         {
                             most = (flights[earlier] > most) ? flights[earlier] : most;
                         }
                         const u64 ratio = (most == 0U) ? ~u64{0} : window * 1024U / (2U * most);
                         out.worst = (ratio > out.worst) ? ratio : out.worst;
                     }
                     window = grown;
                 });
        out.acked = flow.acked_bytes;
        out.dropped = flow.dropped;
        return out;
    };
    const Run exact = run(kCongestionInterfaceVersion, 0U);
    const Run coarse = run(kCongestionInterfaceVersion, kMs);
    const Run ten = run(10U, 996563U); // a 1 ms timer that measured 996.6 us
    const Run seven = run(7U, kMs);
    const Run fourteen = run(14U, kMs);
    INFO("exact " << exact.acked << " bytes, " << exact.dropped << " drops, window " << exact.worst
                  << "/1024\n1 ms " << coarse.acked << ", " << coarse.dropped << ", " << coarse.worst
                  << "/1024\nversion 10 " << ten.acked << ", " << ten.dropped << "\nversion 7 " << seven.acked << ", "
                  << seven.dropped << "\nversion 14 " << fourteen.acked
                  << ", " << fourteen.dropped << ", " << fourteen.worst << "/1024");
    CHECK(coarse.acked * 100U >= exact.acked * 98U);
    CHECK(coarse.dropped <= exact.dropped);
    CHECK_FALSE(ten.acked * 100U >= exact.acked * 98U); // the teeth: one train a turn
    CHECK_FALSE(seven.acked * 100U >= exact.acked * 98U);
    CHECK(exact.worst <= 1024U);
    CHECK(fourteen.worst > 1024U);
}

TEST_CASE("congestion: a host on a 1 ms timer shares a drop-tail bottleneck evenly with another half a turn apart, and "
          "beside an exact-timer host keeps at least version 7's share",
          "[net][net-path][congestion]")
{
    // Two flows of one controller through 1 Gbit/s, 1 ms each way and a 256 KiB drop-tail queue for 10 s: the first
    // flow's share of the bytes acknowledged and the link's use, in thousandths. A 1 ms host's turn bursts its whole
    // datagrams, and a queue the other flow keeps full drops the burst's tail, so beside an exact-timer host it takes
    // about three times the reductions and a fifth of the link (2026-12-05: the same with the train cap and its
    // teaching switched off, so no cap rule moves it; version 7, which bursts the initial window a turn, takes 9.6%).
    struct Share
    {
        u64 first = 0U;
        u64 use = 0U;
    };
    const auto share = [](CongestionAlgorithm algorithm, u32 version, u64 turn_ns, u64 other_turn_ns, u64 phase_ns)
    {
        crd::net::testing::Link link{125000000U, 262144U};
        CongestionPolicy policy = policy_of(algorithm, true);
        policy.version = version;
        crd::net::testing::Flow first(policy, link, kMs, 7U);
        crd::net::testing::Flow other(policy_of(algorithm, true), link, kMs, 11U);
        first.set_turn(turn_ns);
        other.set_turn(other_turn_ns, phase_ns);
        crd::net::testing::run_flows({&first, &other}, 10U * kSecond, [] {});
        const u64 total = first.acked_bytes + other.acked_bytes;
        REQUIRE(total != 0U);
        return Share{first.acked_bytes * 1000U / total, total * 1000U / (125000000U * 10U)};
    };
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        const Share exact = share(algorithm, kCongestionInterfaceVersion, 0U, 0U, 0U);
        const Share coarse = share(algorithm, kCongestionInterfaceVersion, kMs, kMs, kMs / 2U);
        const Share mixed = share(algorithm, kCongestionInterfaceVersion, kMs, 0U, 0U);
        const Share seven = share(algorithm, 7U, kMs, 0U, 0U);
        INFO("exact " << exact.first << " coarse " << coarse.first << " mixed " << mixed.first << " seven "
                      << seven.first);
        // Two exact-timer hosts, and two 1 ms hosts whose turns come half a turn apart, split the link evenly.
        CHECK(exact.first >= 450U);
        CHECK(exact.first <= 550U);
        CHECK(coarse.first >= 450U);
        CHECK(coarse.first <= 550U);
        // Beside an exact-timer host the 1 ms host keeps at least version 7's share and the 17% it took on 2026-12-05.
        CHECK(mixed.first >= seven.first);
        CHECK(mixed.first >= 170U);
        // The link stays full (two NewReno 1 ms hosts half a turn apart use 97.6% of it).
        for (const Share& run : {exact, mixed, seven})
        {
            CHECK(run.use >= 990U);
        }
        CHECK(coarse.use >= 970U);
    }
}

// The window controllers' grid, the oracle a change to their trains, bursts or growth is judged on against the
// commit before it: every row's link share, drops and reductions, printed one row a line for a diff of two builds.
// Hidden (it runs 400 ten-second flows); run it with `crd-net-tests "[.grid]"`.
TEST_CASE("congestion: the window controllers' grid of rates, paths, queues and host turns", "[.grid]")
{
    constexpr u64 rates[] = {12500000U, 125000000U};
    constexpr u64 ways[] = {100000U, kMs, 2U * kMs, 10U * kMs, 20U * kMs};
    constexpr u64 turns[] = {0U, 50000U, 250000U, kMs, 16666667U};
    constexpr u64 queues[] = {65536U, 131072U, 262144U, 524288U};
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
    {
        for (const u64 rate : rates)
        {
            for (const u64 way : ways)
            {
                for (const u64 turn : turns)
                {
                    for (const u64 queue : queues)
                    {
                        crd::net::testing::Flow flow(policy_of(algorithm, true), rate, way, queue);
                        flow.set_turn(turn);
                        flow.run(10U * kSecond);
                        const u64 basis = rate * 10U;
                        // One line under the console's 80 columns: algorithm, rate, one way, turn and queue, then
                        // the link's share in hundredths of a percent, the drops and the reductions.
                        WARN("G" << static_cast<int>(algorithm) << ' ' << rate / 125000U << ' ' << way / 1000U << ' '
                                 << turn / 1000U << ' ' << queue / 1024U << " : " << flow.acked_bytes * 10000U / basis
                                 << ' ' << flow.dropped << ' ' << flow.ctl->state().reductions);
                    }
                }
            }
        }
    }
}
