// crd-net -- QUIC's path MTU discovery (NET-PATH; docs/design/network-foundation.md#pmtu). The search alone: no probes
// without discovery or above the floor, the ceiling probed first, a search to the exact byte for every link MTU, random
// probe losses that fail no size, an IPv6 path's base probed first and its failure, the raise timer that waits for
// data, a lowered ceiling and stale probes, a spurious loss that proves its size, and black hole detection against
// congestion's look-alikes, sparse large packets random loss takes one at a time and a reordered train's losses
// declared a packet at a time, a silence past a probe timeout asking for a canary, and Packet Too Big hints used,
// ignored and shrinking the path. Then connections over paths
// of a fixed MTU: both ends finding it exactly while a transfer runs, the peer's max_udp_payload_size as the ceiling,
// probe losses that reduce no window, a path whose MTU falls mid-transfer found again below it, loss and reordering on
// the way, DATAGRAM sizes following the path, large datagrams alone over a fallen path found from their silence and
// late acknowledgements taken for no black hole, an IPv6 path's base, no probes without discovery, a reporting hop
// found in one probe, and forged or stale reports.

#include "ingress_fixture.hpp"
#include "quic_connection_fixture.hpp"
#include "quic_stream_fixture.hpp"

#include <crd/net/quic_connection.hpp>
#include <crd/net/quic_pmtu.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <memory>
#include <type_traits>

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::crypto;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u64 kSecond = 1000U * kMs;
// How soon a fall is found on the connection cases' 40 ms round trips: mid-transfer, the first suspect detection a
// round trip in and a canary's acknowledgement a round trip later (192 to 240 ms without canaries); before a flight,
// a probe timeout first (464 ms without). Datagrams alone every 30 ms after a suspicion: two canary PINGs, each
// after three datagrams and acknowledged a round trip later (219 ms; 348 ms when the canary waits for a timeout).
// Datagrams alone every 30 ms with no pause: a silence a probe timeout (125 ms) after the first that nothing
// acknowledged asks for a canary, and suspicions follow its acknowledgement (369 ms; none in 2 s without the silence).
// A 1400-byte stream write every 30 ms instead: where the server's own probe timeout fires after the fall (71 ms, on
// two of the four entropy seeds), the acknowledgement it draws restarts the silence's clock and the client's reply to
// its probes finds the fall (174 ms, no silence); elsewhere the silence's canary does (234 ms; none in 2 s without
// the silence).
constexpr u64 kFallFoundNs = 110U * kMs;
// A fall toward one end of a two-way transfer: that end's acknowledgements are lost with its data, so its first
// suspicion waits for the acknowledgement of the first small packet it sent after the fall (a flight's tail: 57 or
// 70 ms over the four entropy seeds, within two round trips), and its first canary's acknowledgement finds the black
// hole a round trip later (97 or 110 ms; without canaries 98 ms on one seed, 120 to 123 ms on the others).
constexpr u64 kOneEndFallFoundNs = 120U * kMs;
constexpr u64 kCanaryFoundNs = 41U * kMs; // a 40 ms round trip: the client acknowledges past a gap at once
constexpr u64 kIdleFallFoundNs = 250U * kMs;
constexpr u64 kCanaryFallFoundNs = 240U * kMs;
constexpr u64 kSilenceFallFoundNs = 380U * kMs;
constexpr u64 kStreamSilenceFallFoundNs = 240U * kMs;
constexpr u64 kServerProbeFallFoundNs = 180U * kMs; // from the server's PING, kServerPingNs after the fall
constexpr u64 kServerPingNs = 5U * kMs;

// Runs the search against a path that carries `carries` bytes: each probe is acknowledged or lost by its size.
// Returns the probes sent.
u32 search(QuicPathMtu& pmtu, u32 carries, u64 now = 0U, bool busy = true)
{
    u32 probes = 0U;
    for (u32 guard = 0U; guard < 200U; ++guard)
    {
        const u32 probe = pmtu.probe(now, busy);
        if (probe == 0U)
        {
            break;
        }
        pmtu.on_probe_sent(probe);
        ++probes;
        if (probe <= carries)
        {
            pmtu.on_probe_acked(probe, now);
        }
        else
        {
            pmtu.on_probe_lost(probe, now);
        }
    }
    return probes;
}

QuicPathMtu started(u32 base, u32 ceiling, bool discovery = true)
{
    QuicPathMtu pmtu;
    pmtu.start(base, ceiling, discovery);
    return pmtu;
}

// Packet `number` of the cases below left `number` milliseconds in.
constexpr u64 at(u64 number)
{
    return number * kMs;
}

// A loss detection at `now_ns` on a path of `rtt_ns` round trips that lost `lost` packets of `bytes` (the oldest
// first, a millisecond apart from `sent_ns`), and nothing smaller.
bool detect_at(QuicPathMtu& pmtu, u64 sent_ns, u32 lost, u64 rtt_ns, u64 now_ns, u32 bytes = 1500U)
{
    for (u32 index = 0U; index < lost; ++index)
    {
        pmtu.on_lost(sent_ns + index * kMs, bytes);
    }
    return pmtu.end_detection(now_ns, rtt_ns);
}

// The same for packets from `oldest` on a path of a millisecond's round trips, declared as the last one left.
bool detect(QuicPathMtu& pmtu, u64 oldest, u32 lost, u32 bytes = 1500U)
{
    return detect_at(pmtu, at(oldest), lost, kMs, at(oldest + lost), bytes);
}

} // namespace

TEST_CASE("QUIC PMTU: no discovery, or a ceiling at the floor, probes nothing", "[net][net-path][quic-pmtu]")
{
    QuicPathMtu off = started(1400U, 1500U, false);
    CHECK(off.state() == QuicPmtuState::Disabled);
    CHECK(off.size() == 1400U); // the base the configuration asserts
    CHECK(off.probe(0U, true) == 0U);
    QuicPathMtu floor = started(1200U, 1200U);
    CHECK(floor.state() == QuicPmtuState::Disabled);
    CHECK(floor.size() == kQuicPmtuFloor);
    CHECK(floor.probe(0U, true) == 0U);
    // Sizes under the floor count as the floor; a base above the ceiling falls to it.
    QuicPathMtu low = started(100U, 100U);
    CHECK(low.size() == kQuicPmtuFloor);
    QuicPathMtu high = started(1500U, 1300U, false);
    CHECK(high.size() == 1300U);
    // Without probes nothing finds a black hole.
    CHECK_FALSE(detect(off, 0U, 3U));
    CHECK_FALSE(detect(off, 3U, 3U));
    CHECK_FALSE(detect(off, 6U, 3U));
    CHECK(off.size() == 1400U);
}

TEST_CASE("QUIC PMTU: a path that carries the ceiling takes one probe", "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    CHECK(pmtu.state() == QuicPmtuState::Searching);
    CHECK(pmtu.size() == kQuicPmtuFloor);
    CHECK(pmtu.probe(0U, false) == 1500U); // the ceiling first, busy or not
    pmtu.on_probe_sent(1500U);
    CHECK(pmtu.probe(0U, true) == 0U); // one at a time
    pmtu.on_probe_acked(1500U, 0U);
    CHECK(pmtu.size() == 1500U);
    CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
    CHECK(pmtu.probe(kQuicPmtuRaiseNs * 2U, true) == 0U); // the ceiling: nothing to raise
    CHECK(pmtu.counters().probes_sent == 1U);
}

TEST_CASE("QUIC PMTU: the search finds every link's size to the byte", "[net][net-path][quic-pmtu]")
{
    // Link MTUs less IPv4's 28 header bytes: the IPv6 minimum, PPPoE over Ethernet, WireGuard, Ethernet, and odd
    // sizes at both ends of the range.
    for (const u32 carries : {1201U, 1232U, 1252U, 1392U, 1420U, 1452U, 1464U, 1472U, 1499U})
    {
        INFO("carries " << carries);
        QuicPathMtu pmtu = started(1200U, 1500U);
        const u32 probes = search(pmtu, carries);
        CHECK(pmtu.size() == carries);
        CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
        // The ceiling, then a halving per size: each failure costs kQuicPmtuMaxProbes probes.
        CHECK(probes <= kQuicPmtuMaxProbes * 10U);
        CHECK(pmtu.counters().probes_lost == probes - pmtu.counters().probes_acked);
    }
    // A wide ceiling and a jumbo path.
    QuicPathMtu jumbo = started(1200U, 9000U);
    CHECK(search(jumbo, 8972U) <= kQuicPmtuMaxProbes * 14U);
    CHECK(jumbo.size() == 8972U);
}

TEST_CASE("QUIC PMTU: a size fails only after three consecutive probe losses", "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    for (u32 attempt = 0U; attempt + 1U < kQuicPmtuMaxProbes; ++attempt)
    {
        REQUIRE(pmtu.probe(0U, true) == 1500U); // the same size again
        pmtu.on_probe_sent(1500U);
        pmtu.on_probe_lost(1500U, 0U); // random loss
    }
    REQUIRE(pmtu.probe(0U, true) == 1500U);
    pmtu.on_probe_sent(1500U);
    pmtu.on_probe_acked(1500U, 0U);
    CHECK(pmtu.size() == 1500U);
    CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
    // A third loss fails the size: the search halves the gap.
    QuicPathMtu failing = started(1200U, 1500U);
    for (u32 attempt = 0U; attempt < kQuicPmtuMaxProbes; ++attempt)
    {
        REQUIRE(failing.probe(0U, true) == 1500U);
        failing.on_probe_sent(1500U);
        failing.on_probe_lost(1500U, 0U);
    }
    CHECK(failing.probe(0U, true) == 1200U + (1499U - 1200U + 1U) / 2U);
    CHECK(failing.size() == kQuicPmtuFloor);
}

TEST_CASE("QUIC PMTU: an IPv6 path probes its base first; a base that fails waits for the raise timer",
          "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(kQuicIpv6BaseDatagram, 1500U);
    CHECK(pmtu.state() == QuicPmtuState::Base);
    CHECK(pmtu.size() == kQuicPmtuFloor); // until the base is acknowledged
    CHECK(pmtu.probe(0U, true) == kQuicIpv6BaseDatagram);
    pmtu.on_probe_sent(kQuicIpv6BaseDatagram);
    pmtu.on_probe_acked(kQuicIpv6BaseDatagram, 0U);
    CHECK(pmtu.size() == kQuicIpv6BaseDatagram);
    CHECK(pmtu.state() == QuicPmtuState::Searching);
    CHECK(pmtu.probe(0U, true) == 1500U);
    search(pmtu, 1452U);
    CHECK(pmtu.size() == 1452U);

    // A broken tunnel that carries less than IPv6's floor: Error at QUIC's floor.
    QuicPathMtu broken = started(kQuicIpv6BaseDatagram, 1500U);
    search(broken, 1210U, 5U * kSecond);
    CHECK(broken.state() == QuicPmtuState::Error);
    CHECK(broken.size() == kQuicPmtuFloor);
    CHECK(broken.counters().probes_lost == kQuicPmtuMaxProbes);
    const u64 raise = 5U * kSecond + kQuicPmtuRaiseNs;
    CHECK(!broken.raise_due(raise - 1U));
    CHECK(broken.probe(raise - 1U, true) == 0U);
    CHECK(broken.raise_due(raise));
    CHECK(broken.probe(raise, false) == 0U); // an idle connection is not kept alive by probes
    CHECK(broken.state() == QuicPmtuState::Error);
    CHECK(broken.probe(raise, true) == kQuicIpv6BaseDatagram);
    CHECK(broken.state() == QuicPmtuState::Base);
    CHECK(!broken.raise_due(raise)); // a search under way reads no `busy`
    // The tunnel was repaired: the base, then the search.
    search(broken, 1400U, raise);
    CHECK(broken.size() == 1400U);
    CHECK(broken.state() == QuicPmtuState::SearchComplete);
}

TEST_CASE("QUIC PMTU: a finished search below the ceiling probes again at its raise timer, while busy",
          "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    search(pmtu, 1400U, kSecond);
    REQUIRE(pmtu.size() == 1400U);
    const u64 raise = kSecond + kQuicPmtuRaiseNs;
    CHECK(!pmtu.raise_due(raise - 1U));
    CHECK(pmtu.probe(raise - 1U, true) == 0U);
    CHECK(pmtu.raise_due(raise));
    CHECK(pmtu.probe(raise, false) == 0U);
    CHECK(pmtu.probe(raise, true) == 1500U); // the ceiling again: the path may have grown
    CHECK(pmtu.state() == QuicPmtuState::Searching);
    CHECK(!pmtu.raise_due(raise));
    CHECK(pmtu.size() == 1400U); // the size found holds while the search runs
    search(pmtu, 1480U, raise);
    CHECK(pmtu.size() == 1480U);
    // Unchanged: the search confirms the size and ends again.
    QuicPathMtu same = started(1200U, 1500U);
    search(same, 1300U);
    search(same, 1300U, kQuicPmtuRaiseNs);
    CHECK(same.size() == 1300U);
    CHECK(same.state() == QuicPmtuState::SearchComplete);
}

TEST_CASE("QUIC PMTU: where no probe is due, probe() names none and changes nothing, busy or not",
          "[net][net-path][quic-pmtu]")
{
    // A connection asks probe_due() before the checks that lead to probe() (send_path_probe): its false must be
    // probe()'s 0 with no state moved, for either `busy`, in every state a search reaches. Seeded walks through the
    // whole interface, with time jumps past the raise timer, compare a byte copy before and after.
    static_assert(std::is_trivially_copyable_v<QuicPathMtu>);
    u64 state = 0x9E3779B97F4A7C15ULL;
    const auto draw = [&state](u64 bound)
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return (state >> 33U) % bound;
    };
    const u32 bases[] = {1200U, 1280U, 1350U};
    const u32 ceilings[] = {1200U, 1400U, 1500U, 9000U};
    const u64 steps[] = {0U, kMs, 10U * kSecond, kQuicPmtuRaiseNs};
    u32 quiet = 0U;
    u32 due = 0U;
    u32 named = 0U;
    for (u32 walk = 0U; walk < 64U; ++walk)
    {
        QuicPathMtu pmtu = started(bases[draw(3U)], ceilings[draw(4U)], draw(8U) != 0U);
        u64 now = kSecond; // a millisecond back is never before 0
        u32 sent = 0U;
        for (u32 step = 0U; step < 400U; ++step)
        {
            now += steps[draw(4U)];
            if (!pmtu.probe_due(now))
            {
                ++quiet;
                for (const bool busy : {false, true})
                {
                    QuicPathMtu copy;
                    std::memcpy(&copy, &pmtu, sizeof(copy));
                    CHECK(copy.probe(now, busy) == 0U);
                    CHECK(std::memcmp(&copy, &pmtu, sizeof(copy)) == 0);
                }
            }
            else
            {
                ++due;
            }
            const u32 size = pmtu.size();
            switch (draw(8U))
            {
            case 0U:
            {
                const u32 probe = pmtu.probe(now, draw(2U) != 0U);
                named += (probe != 0U) ? 1U : 0U;
                if (probe != 0U && draw(4U) != 0U)
                {
                    pmtu.on_probe_sent(probe);
                    sent = probe;
                }
                break;
            }
            case 1U:
                pmtu.on_probe_acked(sent, now);
                break;
            case 2U:
                pmtu.on_probe_lost(sent, now);
                break;
            case 3U:
                pmtu.on_sent(size, now, 100U * kMs);
                break;
            case 4U:
                pmtu.on_acked(now - kMs, (draw(2U) != 0U) ? size : kQuicPmtuFloor);
                break;
            case 5U:
                pmtu.on_lost(now - kMs, size);
                static_cast<void>(pmtu.end_detection(now, kMs));
                break;
            case 6U:
                static_cast<void>(pmtu.on_too_big((sent != 0U) ? sent : size, 1200U + static_cast<u32>(draw(400U)),
                                                  now));
                break;
            default:
                pmtu.limit(1200U + static_cast<u32>(draw(400U)));
                break;
            }
        }
    }
    // Both answers were met often, and so were named probes.
    CHECK(quiet > 1000U);
    CHECK(due > 1000U);
    CHECK(named > 100U);
}

TEST_CASE("QUIC PMTU: the peer's ceiling lowers every bound, and stale probes settle nothing",
          "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    REQUIRE(pmtu.probe(0U, true) == 1500U);
    pmtu.on_probe_sent(1500U);
    pmtu.limit(1350U); // the peer's max_udp_payload_size arrives with the probe in flight
    CHECK(pmtu.ceiling() == 1350U);
    CHECK(pmtu.probe(0U, true) == 0U); // the stale probe is still in flight
    pmtu.on_probe_acked(1500U, 0U);
    CHECK(pmtu.size() == kQuicPmtuFloor); // over the ceiling: proves nothing usable
    CHECK(pmtu.probe(0U, true) == 1350U);
    pmtu.on_probe_sent(1350U);
    pmtu.on_probe_acked(1350U, 0U);
    CHECK(pmtu.size() == 1350U);
    CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
    pmtu.limit(1400U); // raising is no limit
    CHECK(pmtu.ceiling() == 1350U);
    pmtu.limit(1300U);
    CHECK(pmtu.size() == 1300U);
    pmtu.limit(1200U);
    CHECK(pmtu.state() == QuicPmtuState::Disabled);
    CHECK(pmtu.size() == kQuicPmtuFloor);

    // A lost probe over a lowered ceiling counts no failure toward the next size.
    QuicPathMtu lost = started(1200U, 1500U);
    REQUIRE(lost.probe(0U, true) == 1500U);
    lost.on_probe_sent(1500U);
    lost.limit(1400U);
    lost.on_probe_lost(1500U, 0U);
    CHECK(lost.probe(0U, true) == 1400U);
    lost.on_probe_sent(1400U);
    lost.on_probe_acked(1400U, 0U);
    CHECK(lost.size() == 1400U);

    // The base above the peer's ceiling falls to it; at the floor the search starts there.
    QuicPathMtu v6 = started(kQuicIpv6BaseDatagram, 1500U);
    v6.limit(1220U);
    CHECK(v6.state() == QuicPmtuState::Base);
    CHECK(v6.probe(0U, true) == 1220U);
    QuicPathMtu v6_floor = started(kQuicIpv6BaseDatagram, 1500U);
    v6_floor.limit(1200U);
    CHECK(v6_floor.state() == QuicPmtuState::Disabled);

    // A failed base the ceiling lowers to a size a late probe proved fails no more: the raise probes nothing below it.
    QuicPathMtu failed = started(1400U, 1500U);
    for (u32 attempt = 0U; attempt < kQuicPmtuMaxProbes; ++attempt)
    {
        REQUIRE(failed.probe(0U, true) == 1400U);
        failed.on_probe_sent(1400U);
        failed.on_probe_lost(1400U, 0U);
    }
    REQUIRE(failed.state() == QuicPmtuState::Error);
    failed.on_probe_acked(1300U, 0U); // a probe of an earlier search, late
    CHECK(failed.size() == 1300U);
    failed.limit(1300U);
    CHECK(failed.state() == QuicPmtuState::SearchComplete);
    CHECK(failed.probe(kQuicPmtuRaiseNs, true) == 0U); // fuzz_quic_pmtu.cpp found it probing the size it had
}

TEST_CASE("QUIC PMTU: a probe declared lost and then acknowledged proves its size", "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    for (u32 attempt = 0U; attempt < kQuicPmtuMaxProbes; ++attempt)
    {
        REQUIRE(pmtu.probe(0U, true) == 1500U);
        pmtu.on_probe_sent(1500U);
        pmtu.on_probe_lost(1500U, 0U); // a reordering path declares them lost
    }
    REQUIRE(pmtu.probe(0U, true) == 1350U);
    pmtu.on_probe_sent(1350U);
    pmtu.on_probe_acked(1500U, 0U); // the third 1500-byte probe arrives after all (a spurious loss)
    CHECK(pmtu.size() == 1500U);
    pmtu.on_probe_acked(1350U, 0U);
    CHECK(pmtu.size() == 1500U); // a smaller proof lowers nothing
    CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
}

TEST_CASE("QUIC PMTU: black holes are found, and congestion's losses are not taken for one",
          "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    search(pmtu, 1500U);
    REQUIRE(pmtu.size() == 1500U);
    pmtu.on_acked(at(9U), 1500U);
    // Three detections losing only large packets sent after the newest large one acknowledged, and a round trip
    // apart: a black hole.
    CHECK_FALSE(detect(pmtu, 10U, 4U));
    CHECK_FALSE(detect(pmtu, 14U, 2U));
    CHECK(detect(pmtu, 16U, 1U));
    CHECK(pmtu.size() == kQuicPmtuFloor);
    CHECK(pmtu.counters().black_holes == 1U);
    CHECK(pmtu.state() == QuicPmtuState::Searching);
    CHECK(pmtu.probe(0U, true) == 1200U + (1499U - 1200U + 1U) / 2U); // below the size that failed
    search(pmtu, 1300U);
    CHECK(pmtu.size() == 1300U);

    // Congestion: each detection's acknowledgement of a later large packet clears the suspicion.
    QuicPathMtu congested = started(1200U, 1500U);
    search(congested, 1500U);
    u64 next = 0U;
    for (u32 round = 0U; round < 10U; ++round)
    {
        congested.on_lost(at(next), 1500U);
        congested.on_lost(at(next + 1U), 1500U);
        congested.on_acked(at(next + 2U), 1500U); // the same ACK frame acknowledges what followed
        CHECK_FALSE(congested.end_detection(0U, kMs));
        next += 3U;
    }
    // Losses that a later large acknowledgement explains after the detection.
    CHECK_FALSE(detect(congested, next, 2U));
    CHECK_FALSE(detect(congested, next + 2U, 2U));
    congested.on_acked(at(next + 4U), 1500U);
    CHECK_FALSE(detect(congested, next + 5U, 2U));
    CHECK_FALSE(detect(congested, next + 7U, 2U));
    // A detection that lost a small packet too, or packets older than the newest large one acknowledged, is none.
    congested.on_lost(at(next + 9U), 1500U);
    congested.on_lost(at(next + 10U), 1100U);
    CHECK_FALSE(congested.end_detection(0U, kMs));
    CHECK_FALSE(detect(congested, next, 1U));
    CHECK_FALSE(detect(congested, next + 1U, 1U));
    CHECK(congested.size() == 1500U);
    CHECK(congested.counters().black_holes == 0U);
    // Small packets acknowledged clear nothing; detections that lost nothing count nothing.
    congested.on_acked(at(next + 40U), 1200U);
    CHECK_FALSE(congested.end_detection(0U, kMs));
    // Three suspect detections a round trip apart, but five large packets lost in them: random loss's look-alike.
    CHECK_FALSE(detect(congested, next + 20U, 1U));
    CHECK(congested.counters().black_holes == 0U);
    CHECK(detect(congested, next + 21U, 1U));
    CHECK(congested.counters().black_holes == 1U);

    // At the floor there is nothing to fall back from.
    QuicPathMtu floor = started(1200U, 1500U);
    CHECK_FALSE(detect(floor, 0U, 1U));
    CHECK_FALSE(detect(floor, 1U, 1U));
    CHECK_FALSE(detect(floor, 2U, 1U));

    // An IPv6 path falls to QUIC's floor and probes its base again; a probe in flight then settles as a stale one.
    QuicPathMtu v6 = started(kQuicIpv6BaseDatagram, 1500U);
    search(v6, 1452U);
    REQUIRE(v6.size() == 1452U);
    v6.limit(1500U);
    REQUIRE(v6.probe(kQuicPmtuRaiseNs, true) == 1500U);
    v6.on_probe_sent(1500U);
    CHECK_FALSE(detect(v6, 0U, 2U, 1452U));
    CHECK_FALSE(detect(v6, 2U, 2U, 1452U));
    CHECK(detect(v6, 4U, 2U, 1452U));
    CHECK(v6.state() == QuicPmtuState::Base);
    CHECK(v6.size() == kQuicPmtuFloor);
    v6.on_probe_lost(1500U, 0U); // the stale probe
    CHECK(v6.probe(0U, true) == kQuicIpv6BaseDatagram);
    search(v6, 1280U);
    CHECK(v6.size() == 1280U);
}


TEST_CASE("QUIC PMTU: a train a small packet overtook, declared lost a packet at a time, passes for no black hole",
          "[net][net-path][quic-pmtu]")
{
    // A delay spike that ends mid-train (a LEO handover's) on a path of 50 ms round trips: ten large packets paced a
    // millisecond apart from 10 ms keep its delay, and a 42-byte packet sent after it ends is acknowledged before
    // them. RFC 9002's time threshold then declares the train lost a packet a detection: ten suspect detections, sent
    // within the 9 ms the overtaking took, less than a round trip.
    constexpr u64 rtt = 50U * kMs;
    QuicPathMtu pmtu = started(1200U, 1500U);
    search(pmtu, 1500U);
    REQUIRE(pmtu.size() == 1500U);
    pmtu.on_acked(at(9U), 1500U);
    pmtu.on_acked(at(20U), 42U);
    for (u32 index = 0U; index < 10U; ++index)
    {
        CHECK_FALSE(detect_at(pmtu, at(10U + index), 1U, rtt, (60U + index) * kMs));
    }
    CHECK(pmtu.size() == 1500U);
    CHECK(pmtu.counters().black_holes == 0U);
    // The train arrives after all (spurious losses), which clears the suspicion.
    for (u64 number = 10U; number < 20U; ++number)
    {
        pmtu.on_acked(at(number), 1500U);
    }
    // Flights then lost whole: three suspect detections sent within a round trip are none yet, and the next one a
    // round trip after the first is a black hole.
    CHECK_FALSE(detect_at(pmtu, 75U * kMs, 4U, rtt, 110U * kMs));
    CHECK_FALSE(detect_at(pmtu, 90U * kMs, 4U, rtt, 125U * kMs));
    CHECK_FALSE(detect_at(pmtu, 124U * kMs, 4U, rtt, 165U * kMs));
    CHECK(pmtu.size() == 1500U);
    CHECK(detect_at(pmtu, 125U * kMs, 4U, rtt, 170U * kMs));
    CHECK(pmtu.size() == kQuicPmtuFloor);
    CHECK(pmtu.counters().black_holes == 1U);

    // A spurious loss of the oldest suspect starts the span at the next one kept.
    QuicPathMtu later = started(1200U, 1500U);
    search(later, 1500U);
    CHECK_FALSE(detect_at(later, 0U, 2U, rtt, 40U * kMs));
    CHECK_FALSE(detect_at(later, 20U * kMs, 2U, rtt, 60U * kMs));
    later.on_acked(0U, 1500U);
    CHECK_FALSE(detect_at(later, 50U * kMs, 2U, rtt, 90U * kMs));
    CHECK_FALSE(detect_at(later, 69U * kMs, 2U, rtt, 109U * kMs)); // six losses held, within a round trip
    CHECK(detect_at(later, 70U * kMs, 2U, rtt, 110U * kMs));
}

TEST_CASE("QUIC PMTU: only an acknowledgement as large as a suspicion's losses clears it", "[net][net-path][quic-pmtu]")
{
    constexpr u64 rtt = 40U * kMs;
    // A path fallen to 1300 bytes still carries 1250: acknowledgements of those after 1500-byte losses prove nothing,
    // neither for a suspicion held nor for the losses of a later detection.
    QuicPathMtu fallen = started(1200U, 1500U);
    search(fallen, 1500U);
    fallen.on_acked(at(9U), 1500U);
    CHECK_FALSE(detect_at(fallen, at(10U), 2U, rtt, at(55U)));
    fallen.on_acked(at(12U), 1250U);
    fallen.on_acked(at(30U), 1250U);
    CHECK_FALSE(detect_at(fallen, at(25U), 2U, rtt, at(71U)));
    CHECK(detect_at(fallen, at(50U), 2U, rtt, at(96U)));
    CHECK(fallen.counters().black_holes == 1U);

    // Losses of 1300 bytes, cleared by a packet as large: the two suspicions left are no black hole. One of 1250 then
    // clears none, and the next detection a round trip after the oldest kept is one.
    QuicPathMtu mixed = started(1200U, 1500U);
    search(mixed, 1500U);
    CHECK_FALSE(detect_at(mixed, at(0U), 1U, rtt, at(45U), 1300U));
    mixed.on_acked(at(1U), 1300U);
    CHECK_FALSE(detect_at(mixed, at(30U), 2U, rtt, at(75U), 1300U));
    CHECK_FALSE(detect_at(mixed, at(50U), 2U, rtt, at(95U), 1300U));
    mixed.on_acked(at(52U), 1250U);
    CHECK(mixed.size() == 1500U);
    CHECK(detect_at(mixed, at(75U), 2U, rtt, at(120U), 1300U));
}

TEST_CASE("QUIC PMTU: sparse large packets lost one a detection pass for a black hole only once six are lost",
          "[net][net-path][quic-pmtu]")
{
    // Datagrams of seeded sizes over a path losing 10%: the large ones go 30 ms apart, each declared lost alone 80 ms
    // after it left (the hostile datagram case's seed 6 lost three in a row, which once passed for a black hole).
    constexpr u64 rtt = 41U * kMs;
    for (const bool clear : {false, true})
    {
        INFO((clear ? "cleared" : "held"));
        QuicPathMtu pmtu = started(1200U, 1472U);
        search(pmtu, 1472U);
        pmtu.on_acked(at(0U), 1472U);
        for (u32 index = 1U; index < kQuicPmtuBlackHoleLosses; ++index)
        {
            CHECK_FALSE(detect_at(pmtu, at(30U * index), 1U, rtt, at(30U * index + 80U), 1472U));
        }
        CHECK(pmtu.size() == 1472U);
        if (clear)
        {
            // One as large, sent after them, arrived: the five were random loss, and the count starts again.
            pmtu.on_acked(at(30U * kQuicPmtuBlackHoleLosses - 10U), 1472U);
        }
        const u64 last = 30U * kQuicPmtuBlackHoleLosses;
        CHECK(detect_at(pmtu, at(last), 1U, rtt, at(last + 80U), 1472U) == !clear);
        CHECK(pmtu.size() == (clear ? 1472U : kQuicPmtuFloor));
        CHECK(pmtu.counters().black_holes == (clear ? 0U : 1U));
    }
}

TEST_CASE("QUIC PMTU: a late acknowledgement clears the detection a full suspicion joined to the newest",
          "[net][net-path][quic-pmtu]")
{
    constexpr u64 rtt = 41U * kMs;
    QuicPathMtu pmtu = started(1200U, 1472U);
    search(pmtu, 1472U);
    pmtu.on_acked(at(0U), 1472U);
    for (u64 index = 1U; index <= 4U; ++index)
    {
        CHECK_FALSE(detect_at(pmtu, at(30U * index), 1U, rtt, at(30U * index + 80U), 1472U));
    }
    // The packet the third detection lost arrives after all: it and the fourth, joined to it, leave no count behind,
    // and six more losses are a black hole's evidence again.
    pmtu.on_acked(at(90U), 1472U);
    for (u64 index = 5U; index < 5U + kQuicPmtuBlackHoleLosses - 1U; ++index)
    {
        CHECK_FALSE(detect_at(pmtu, at(30U * index), 1U, rtt, at(30U * index + 80U), 1472U));
    }
    CHECK(pmtu.size() == 1472U);
    const u64 last = 30U * (5U + kQuicPmtuBlackHoleLosses - 1U);
    CHECK(detect_at(pmtu, at(last), 1U, rtt, at(last + 80U), 1472U));
    CHECK(pmtu.counters().black_holes == 1U);
}

TEST_CASE("QUIC PMTU: a held suspicion asks for a datagram of the floor after each three larger ones",
          "[net][net-path][quic-pmtu]")
{
    constexpr u64 rtt = 40U * kMs;
    QuicPathMtu pmtu = started(1200U, 1500U);
    search(pmtu, 1500U);
    for (u32 index = 0U; index < 10U; ++index)
    {
        pmtu.on_sent(1500U, 0U, kNeverNs);
        CHECK_FALSE(pmtu.canary()); // nothing suspected: every datagram keeps the size in use
    }
    CHECK_FALSE(detect_at(pmtu, at(10U), 2U, rtt, at(55U)));
    CHECK(pmtu.canary()); // three larger ones left already
    pmtu.on_sent(1200U, 0U, kNeverNs);
    CHECK_FALSE(pmtu.canary());
    for (u32 index = 0U; index < kQuicPmtuCanaryAfter; ++index)
    {
        CHECK_FALSE(pmtu.canary());
        pmtu.on_sent(1400U, 0U, kNeverNs);
    }
    CHECK(pmtu.canary());
    pmtu.on_sent(900U, 0U, kNeverNs); // any datagram of the floor or less is one
    CHECK_FALSE(pmtu.canary());
    // An acknowledgement that clears the suspicion ends the canaries.
    pmtu.on_sent(1500U, 0U, kNeverNs);
    pmtu.on_sent(1500U, 0U, kNeverNs);
    pmtu.on_sent(1500U, 0U, kNeverNs);
    REQUIRE(pmtu.canary());
    pmtu.on_acked(at(20U), 1500U);
    CHECK_FALSE(pmtu.canary());

    // So do a black hole, and a ceiling under the size in use.
    CHECK_FALSE(detect_at(pmtu, at(30U), 2U, rtt, at(75U)));
    CHECK_FALSE(detect_at(pmtu, at(50U), 2U, rtt, at(95U)));
    REQUIRE(pmtu.canary());
    CHECK(detect_at(pmtu, at(70U), 2U, rtt, at(115U)));
    CHECK_FALSE(pmtu.canary());
    QuicPathMtu lowered = started(1200U, 1500U);
    search(lowered, 1500U);
    lowered.on_sent(1500U, 0U, kNeverNs);
    lowered.on_sent(1500U, 0U, kNeverNs);
    lowered.on_sent(1500U, 0U, kNeverNs);
    CHECK_FALSE(detect_at(lowered, at(10U), 1U, rtt, at(55U)));
    REQUIRE(lowered.canary());
    lowered.limit(1400U);
    CHECK_FALSE(lowered.canary());
}

TEST_CASE("QUIC PMTU: a silence past a probe timeout asks for a canary each probe timeout until an acknowledgement",
          "[net][net-path][quic-pmtu]")
{
    constexpr u64 pto = 70U * kMs;
    QuicPathMtu pmtu = started(1200U, 1500U);
    search(pmtu, 1500U);
    // Large packets every 30 ms that nothing acknowledges: the one leaving past a probe timeout after the first starts
    // it, the clock running from the first and never from the newest.
    u64 now = at(0U);
    for (; now <= at(0U) + pto; now += 30U * kMs)
    {
        pmtu.on_sent(1500U, now, pto);
        CHECK_FALSE(pmtu.canary());
    }
    pmtu.on_sent(1500U, now, pto);
    CHECK(pmtu.canary());
    CHECK(pmtu.counters().silences == 1U);
    // The canary ends it: the next is asked for a probe timeout after the next large packet, unless an
    // acknowledgement comes first.
    pmtu.on_sent(1200U, now, pto);
    const u64 restart = now + 30U * kMs;
    for (u32 index = 0U; index < kQuicPmtuCanaryAfter; ++index)
    {
        pmtu.on_sent(1500U, restart + index * 30U * kMs, pto);
        CHECK_FALSE(pmtu.canary());
    }
    pmtu.on_sent(1500U, restart + pto, pto);
    CHECK_FALSE(pmtu.canary()); // a probe timeout after the first, not past it
    pmtu.on_sent(1500U, restart + pto + 1U, pto);
    CHECK(pmtu.canary());
    CHECK(pmtu.counters().silences == 2U);
    // Any acknowledgement ends it, a small packet's too (the canary's: suspicions of the losses it declares follow),
    // and the clock starts again at the next large packet.
    now = restart + pto + 1U;
    pmtu.on_acked(now, 1200U);
    CHECK_FALSE(pmtu.canary());
    pmtu.on_sent(1500U, now += 30U * kMs, pto);
    pmtu.on_sent(1500U, now + pto + 1U, pto);
    CHECK(pmtu.canary());
    CHECK(pmtu.counters().silences == 3U);
    // A probe's acknowledgement ends it too; so do a lower ceiling and a black hole.
    pmtu.on_probe_acked(1500U, now);
    CHECK_FALSE(pmtu.canary());
    pmtu.on_sent(1500U, now, pto);
    pmtu.on_sent(1500U, now + 2U * pto, pto);
    REQUIRE(pmtu.canary());
    pmtu.limit(1400U);
    CHECK_FALSE(pmtu.canary());
    pmtu.on_sent(1400U, now, pto);
    pmtu.on_sent(1400U, now + 2U * pto, pto);
    REQUIRE(pmtu.canary());
    CHECK_FALSE(detect_at(pmtu, at(10U), 2U, 40U * kMs, at(55U), 1400U));
    CHECK_FALSE(detect_at(pmtu, at(60U), 2U, 40U * kMs, at(105U), 1400U));
    CHECK(detect_at(pmtu, at(110U), 2U, 40U * kMs, at(155U), 1400U));
    CHECK_FALSE(pmtu.canary());
    CHECK(pmtu.counters().silences == 5U);

    // The floor, a size no search raised and a path without discovery have no silence: nothing larger to lose.
    QuicPathMtu floor = started(1200U, 1500U);
    floor.on_sent(1500U, 0U, pto);
    floor.on_sent(1500U, 2U * pto, pto);
    QuicPathMtu fixed = started(1232U, 1500U, false);
    fixed.on_sent(1232U, 0U, pto);
    fixed.on_sent(1232U, 2U * pto, pto);
    CHECK(floor.counters().silences + fixed.counters().silences == 0U);
    CHECK_FALSE(floor.canary());
    CHECK_FALSE(fixed.canary());
}

TEST_CASE("QUIC PMTU: a Packet Too Big hint fails a probe at once and the next probe tries its limit",
          "[net][net-path][quic-pmtu]")
{
    QuicPathMtu pmtu = started(1200U, 1500U);
    REQUIRE(pmtu.probe(0U, true) == 1500U);
    pmtu.on_probe_sent(1500U);
    CHECK(pmtu.on_too_big(1500U, 1400U, 0U));
    CHECK(pmtu.size() == kQuicPmtuFloor); // a hint raises nothing
    CHECK(pmtu.probe(0U, true) == 1400U); // without waiting for the probe's loss
    pmtu.on_probe_sent(1400U);
    pmtu.on_probe_lost(1500U, 0U); // the probe the hint answered settles as a stale one
    CHECK(pmtu.probe(0U, true) == 0U);
    pmtu.on_probe_acked(1400U, 0U);
    CHECK(pmtu.size() == 1400U);
    CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
    CHECK(pmtu.counters().hints == 1U);
    CHECK(pmtu.counters().probes_sent == 2U);

    // A limit the next probe finds wrong (a hop that lies low, or a route that changed): the search goes on below it.
    QuicPathMtu low = started(1200U, 1500U);
    REQUIRE(low.probe(0U, true) == 1500U);
    low.on_probe_sent(1500U);
    REQUIRE(low.on_too_big(1500U, 1400U, 0U));
    CHECK(search(low, 1300U) > 1U);
    CHECK(low.size() == 1300U);
}

TEST_CASE("QUIC PMTU: Packet Too Big hints inconsistent with the search are ignored", "[net][net-path][quic-pmtu]")
{
    QuicPathMtu off = started(1200U, 1500U, false);
    CHECK_FALSE(off.on_too_big(1500U, 1300U, 0U)); // no discovery
    QuicPathMtu v6 = started(kQuicIpv6BaseDatagram, 1500U);
    CHECK_FALSE(v6.on_too_big(1500U, kQuicIpv6BaseDatagram - 1U, 0U)); // under the base
    QuicPathMtu pmtu = started(1200U, 1500U);
    CHECK_FALSE(pmtu.on_too_big(1500U, kQuicPmtuFloor - 1U, 0U)); // under QUIC's floor (RFC 9000 section 14.2.1)
    CHECK_FALSE(pmtu.on_too_big(1400U, 1400U, 0U));               // the datagram fit
    CHECK_FALSE(pmtu.on_too_big(1300U, 1400U, 0U));               // larger than the datagram
    CHECK(pmtu.counters().hints == 0U);
    CHECK(pmtu.counters().hints_ignored == 3U);
    CHECK(pmtu.probe(0U, true) == 1500U); // the search as before
    CHECK(off.counters().hints_ignored == 1U);
    CHECK(v6.counters().hints_ignored == 1U);

    // A stale datagram above the size found, with a limit at or above that size, changes nothing.
    QuicPathMtu found = started(1200U, 1500U);
    REQUIRE(search(found, 1400U) != 0U);
    CHECK(found.on_too_big(1500U, 1450U, 0U));
    CHECK(found.size() == 1400U);
    CHECK(found.state() == QuicPmtuState::SearchComplete);
    CHECK(found.probe(0U, true) == 0U);
}

TEST_CASE("QUIC PMTU: a Packet Too Big hint under the size in use falls to the floor and searches up to it",
          "[net][net-path][quic-pmtu]")
{
    for (const u32 base : {kQuicPmtuFloor, kQuicIpv6BaseDatagram})
    {
        INFO("base " << base);
        QuicPathMtu pmtu = started(base, 1500U);
        REQUIRE(search(pmtu, 1500U) != 0U);
        REQUIRE(pmtu.size() == 1500U);
        CHECK(pmtu.on_too_big(1500U, 1380U, kSecond));
        CHECK(pmtu.size() == kQuicPmtuFloor);
        CHECK(pmtu.counters().black_holes == 0U); // no loss had to find it
        if (base > kQuicPmtuFloor)
        {
            CHECK(pmtu.state() == QuicPmtuState::Base);
            REQUIRE(pmtu.probe(kSecond, true) == base);
            pmtu.on_probe_sent(base);
            pmtu.on_probe_acked(base, kSecond);
        }
        CHECK(pmtu.probe(kSecond, true) == 1380U); // the limit first
        pmtu.on_probe_sent(1380U);
        pmtu.on_probe_acked(1380U, kSecond);
        CHECK(pmtu.size() == 1380U);
        CHECK(pmtu.state() == QuicPmtuState::SearchComplete);
        // The raise timer searches from the ceiling again: the hint bounds this search alone.
        CHECK(pmtu.probe(kSecond + kQuicPmtuRaiseNs, true) == 1500U);
    }
}

// ---- Connections over paths of a fixed MTU ----

namespace
{
constexpr u8 kClientCid[8] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7};
constexpr u8 kInitialDcid[8] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7};
constexpr u64 kStream = 0U;
constexpr u32 kCeiling = static_cast<u32>(kDatagram);

QuicConnectionConfig path_config(QuicSide side, const Identity& identity, usize seed)
{
    QuicConnectionConfig config = config_for(side, identity, QuicVersion::V1, seed);
    QuicStreamLimits& limits = config.streams;
    limits.peer_bidi = 1U;
    limits.local_bidi = 1U;
    limits.receive_bytes = 1U << 20U;
    limits.send_bytes = 1U << 20U;
    limits.stream_window = 1U << 20U;
    limits.connection_window = 1U << 22U;
    limits.connection_max_window = 1U << 22U;
    config.datagrams.max_frame_bytes = kCeiling;
    config.datagrams.receive_bytes = 1U << 16U;
    config.datagrams.receive_count = 64U;
    config.datagrams.send_bytes = 1U << 16U;
    config.datagrams.send_count = 64U;
    config.sent_packets = 1024U;
    config.sent_frames = 4096U;
    config.max_datagram_bytes = kCeiling;
    return config;
}

// The client writes `total` bytes of the pattern on `stream` (one it opens); the server reads them.
struct Bulk
{
    QuicConnection& client;
    QuicConnection& server;
    u64 total = 0U;
    u64 written = 0U;
    u64 read = 0U;
    u64 stream = kStream;

    bool step()
    {
        if (written < total)
        {
            static_cast<void>(write_pattern(client.streams(), stream, written, total, stream, false));
        }
        QuicStreamEvent event;
        while (server.streams().poll(event))
        {
        }
        while (client.streams().poll(event))
        {
        }
        if (server.streams().recv_state(stream) != QuicRecvState::None)
        {
            static_cast<void>(drain(server.streams(), stream, read, stream));
        }
        return read >= total;
    }
};

// A client and a server of path_config() that `edit(side, config)` changes first, over a path of `mtu` both ways.
struct Pair
{
    Identity identity;
    CountingAllocator allocator;
    std::unique_ptr<QuicConnection> ends[2];
    QuicConnection& client;
    QuicConnection& server;
    std::unique_ptr<Net> net;

    template <typename Edit>
    Pair(usize mtu, Edit edit, usize seed = 0U)
        : ends{build(QuicSide::Client, edit, seed), build(QuicSide::Server, edit, seed + 1U)}, client(*ends[0]),
          server(*ends[1])
    {
        REQUIRE(client.ready());
        REQUIRE(server.ready());
        REQUIRE(client.connect(ConstSpan<u8>(kClientCid, sizeof(kClientCid)),
                               ConstSpan<u8>(kInitialDcid, sizeof(kInitialDcid)), kStartNs));
        net = std::make_unique<Net>(client, server);
        for (Path& path : net->path)
        {
            path.delay_ns = 20U * kMs;
            path.mtu = mtu;
        }
    }

    explicit Pair(usize mtu, usize seed = 0U) : Pair(mtu, [](QuicSide, QuicConnectionConfig&) {}, seed) {}

    template <typename Edit> std::unique_ptr<QuicConnection> build(QuicSide side, Edit& edit, usize seed)
    {
        QuicConnectionConfig config = path_config(side, identity, seed);
        edit(side, config);
        return std::make_unique<QuicConnection>(allocator, config);
    }

    void confirm()
    {
        REQUIRE(net->run_until([&] { return client.confirmed() && server.confirmed(); }));
        u64 id = 0U;
        REQUIRE(client.streams().open(true, id) == QuicStreamError::None);
        REQUIRE(id == kStream);
    }

    [[nodiscard]] bool searched() const
    {
        return client.path_mtu().state() == QuicPmtuState::SearchComplete &&
               server.path_mtu().state() == QuicPmtuState::SearchComplete;
    }
};

// When end `from` first sent a datagram of QUIC's floor once armed (kNeverNs: none): a canary, while the
// connection's data is larger and no probe timeout is pending.
class FirstFloor final : public Filter
{
public:
    FirstFloor(const Net& net, usize from) : m_net(net), m_from(from) {}

    void sent(usize from, ConstSpan<u8> datagram) override
    {
        if (from == m_from && datagram.size() == kQuicPmtuFloor && at == kNeverNs)
        {
            at = m_net.now;
        }
    }
    bool drop(usize /*from*/, ConstSpan<u8> /*datagram*/) override { return false; }

    u64 at = kNeverNs;

private:
    const Net& m_net;
    usize m_from = 0U;
};

// The datagrams of at most QUIC's floor end `from` sends: its canaries, while its data is larger and no probe timeout
// is pending (QuicPathMtu::on_sent()).
class Floors final : public Filter
{
public:
    explicit Floors(usize from) : m_from(from) {}

    void sent(usize from, ConstSpan<u8> datagram) override
    {
        count += (from == m_from && datagram.size() <= kQuicPmtuFloor) ? 1U : 0U;
    }
    bool drop(usize /*from*/, ConstSpan<u8> /*datagram*/) override { return false; }

    usize count = 0U;

private:
    usize m_from = 0U;
};

} // namespace

TEST_CASE("QUIC PMTU: both ends find the path's MTU exactly while a transfer runs", "[net][net-path][quic-pmtu]")
{
    for (const usize mtu : {1232U, 1280U, 1452U, 1472U, 1500U})
    {
        INFO("path " << mtu);
        Pair pair(mtu);
        pair.confirm();
        // The handshake keeps to the floor: nothing over 1200 bytes before confirmation.
        CHECK(pair.net->largest[0] == kQuicPmtuFloor);
        Bulk bulk{pair.client, pair.server, 1U << 19U};
        REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
        CHECK(pair.client.path_mtu().size() == mtu);
        CHECK(pair.server.path_mtu().size() == mtu);
        CHECK(bulk.read == bulk.total);
        // Probe losses reduced no window (RFC 9000 section 14.4), and nothing else was lost.
        CHECK(pair.client.congestion().state().reductions == 0U);
        CHECK(pair.server.congestion().state().reductions == 0U);
        CHECK(pair.client.counters().path_probes == pair.client.path_mtu().counters().probes_sent);
        const u64 failed_probes = pair.client.path_mtu().counters().probes_lost;
        CHECK(pair.net->dropped[0] == failed_probes);
        // Data took the size found: the window's unit grew with it.
        CHECK(pair.client.congestion().window() > 10U * mtu);
    }
}

TEST_CASE("QUIC PMTU: the peer's max_udp_payload_size is the ceiling", "[net][net-path][quic-pmtu]")
{
    Pair pair(1500U,
              [](QuicSide side, QuicConnectionConfig& config)
              {
                  if (side == QuicSide::Server)
                  {
                      config.parameters.max_udp_payload_size = 1350U;
                  }
                  else
                  {
                      config.max_datagram_bytes = 1400U; // and this side's own ceiling the other way
                  }
              });
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
    CHECK(pair.client.path_mtu().size() == 1350U);
    CHECK(pair.server.path_mtu().size() == kCeiling);
    CHECK(pair.net->largest[0] == 1350U);
    CHECK(pair.client.datagrams().max_payload() == 1350U - kQuicShortPacketOverhead - 3U);
}

TEST_CASE("QUIC PMTU: a path whose MTU falls mid-transfer is a black hole found and searched below",
          "[net][net-path][quic-pmtu]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno})
    {
        INFO("algorithm " << static_cast<int>(algorithm));
        // Flow control holds the window the path's queue holds (the Net's flights).
        Pair pair(1500U,
                  [&](QuicSide, QuicConnectionConfig& config)
                  {
                      config.congestion.algorithm = algorithm;
                      config.streams.stream_window = 1U << 18U;
                      config.streams.connection_window = 1U << 18U;
                      config.streams.connection_max_window = 1U << 18U;
                  });
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 19U};
        REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
        REQUIRE(pair.client.path_mtu().size() == 1500U);
        bulk.total += 1U << 20U;
        // A route change onto a tunnel: the path now carries 1380 bytes, and drops larger datagrams unreported.
        const u64 midway = bulk.read + (1U << 18U);
        REQUIRE(pair.net->run_until([&] { return bulk.read >= midway || bulk.step(); }));
        for (Path& path : pair.net->path)
        {
            path.mtu = 1380U;
        }
        const u64 fell = pair.net->now;
        // A suspicion's canaries keep to the window as data does, also when only an acknowledgement is owed.
        OverWindow sender(pair.client, 0U);
        pair.net->filter = &sender;
        REQUIRE(pair.net->run_until(
            [&]
            {
                static_cast<void>(bulk.step());
                return pair.client.path_mtu().counters().black_holes != 0U;
            }));
        pair.net->filter = nullptr;
        CHECK(pair.net->now - fell <= kFallFoundNs);
        CHECK(sender.past == 0U);
        REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }, 600U * kSecond));
        CHECK(pair.client.path_mtu().counters().black_holes == 1U);
        CHECK(pair.client.path_mtu().size() == 1380U);
        // The server sends only acknowledgements, which the path still carries: nothing of its own was lost.
        CHECK(pair.server.path_mtu().counters().black_holes == 0U);
        CHECK(bulk.read == bulk.total);
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC PMTU: a path that falls toward one end of a two-way transfer is a black hole that end finds",
          "[net][net-path][quic-pmtu]")
{
    // The server's acknowledgements ride in its full data packets, which the fallen path drops with the data: the
    // client then hears nothing either, and only the server's own black hole detection ends the silence.
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        INFO("seed " << seed);
        Pair pair(
            1500U,
            [&](QuicSide, QuicConnectionConfig& config)
            {
                config.streams.stream_window = 1U << 18U;
                config.streams.connection_window = 1U << 18U;
                config.streams.connection_max_window = 1U << 18U;
            },
            seed);
        pair.confirm();
        u64 id = 0U;
        REQUIRE(pair.server.streams().open(true, id) == QuicStreamError::None);
        Bulk up{pair.client, pair.server, 1U << 19U};
        Bulk down{pair.server, pair.client, 1U << 19U, 0U, 0U, id};
        const auto both = [&]
        {
            const bool sent = up.step();
            return down.step() && sent;
        };
        REQUIRE(pair.net->run_until([&] { return both() && pair.searched(); }));
        up.total += 1U << 20U;
        down.total += 1U << 20U;
        const u64 midway = down.read + (1U << 18U);
        REQUIRE(pair.net->run_until(
            [&]
            {
                static_cast<void>(both());
                return down.read >= midway;
            }));
        pair.net->path[1].mtu = 1300U; // toward the client alone
        const u64 fell = pair.net->now;
        FirstFloor canary(*pair.net, 1U);
        OverWindow server(pair.server, 1U, &canary);
        OverWindow client(pair.client, 0U, &server);
        pair.net->filter = &client;
        REQUIRE(pair.net->run_until(
            [&]
            {
                static_cast<void>(both());
                return pair.server.path_mtu().counters().black_holes != 0U;
            }));
        pair.net->filter = nullptr;
        CHECK(pair.net->now - fell <= kOneEndFallFoundNs);
        CHECK(server.past == 0U);
        CHECK(client.past == 0U);
        REQUIRE(canary.at != kNeverNs);
        CHECK(pair.net->now - canary.at <= kCanaryFoundNs);
        REQUIRE(pair.net->run_until([&] { return both() && pair.searched(); }, 600U * kSecond));
        CHECK(pair.server.path_mtu().counters().black_holes == 1U);
        CHECK(pair.server.path_mtu().size() == 1300U);
        CHECK(pair.client.path_mtu().counters().black_holes == 0U);
        CHECK(pair.client.path_mtu().size() == 1500U);
        CHECK(up.read == up.total);
        CHECK(down.read == down.total);
        CHECK(pair.server.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC PMTU: the search holds over loss, duplication and reordering", "[net][net-path][quic-pmtu]")
{
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        INFO("seed " << seed);
        Pair pair(1420U, seed);
        pair.net->rng.state = seed + 11U;
        for (Path& path : pair.net->path)
        {
            path.loss = 20U;
            path.duplicate = 10U;
            path.jitter_ns = 10U * kMs;
        }
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 19U};
        REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }, 600U * kSecond));
        CHECK(pair.client.path_mtu().size() == 1420U);
        CHECK(pair.server.path_mtu().size() == 1420U);
        CHECK(pair.client.path_mtu().counters().black_holes == 0U);
        CHECK(bulk.read == bulk.total);
    }
}

TEST_CASE("QUIC PMTU: over a lossy path the search ends while a bulk transfer runs, its probes leaving between "
          "recovery periods",
          "[net][net-path][quic-pmtu]")
{
    // No probe joins a flight while the controller is in a recovery period (QuicConnection::send_path_probe), yet at
    // 2% loss each way, with a period nearly every round trip, the searches end inside the first 1.3 MB of 8 MiB, as
    // early as without that rule (5.01 against 5.07 MB summed over 8 seeds).
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        INFO("seed " << seed);
        Pair pair(1420U, seed);
        pair.net->rng.state = seed + 11U;
        for (Path& path : pair.net->path)
        {
            path.loss = 20U;
            path.duplicate = 10U;
            path.jitter_ns = 10U * kMs;
        }
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        u64 searched_at = bulk.total;
        REQUIRE(pair.net->run_until(
            [&]
            {
                const bool done = bulk.step();
                searched_at = (searched_at == bulk.total && pair.searched()) ? bulk.read : searched_at;
                return done;
            },
            600U * kSecond));
        CHECK(searched_at < bulk.total / 4U);
        CHECK(pair.client.path_mtu().size() == 1420U);
    }
}

TEST_CASE("QUIC PMTU: DATAGRAM frames grow with the path and a fall drops the queued ones that no longer fit",
          "[net][net-path][quic-pmtu][quic-datagram]")
{
    Pair pair(1500U);
    pair.confirm();
    // Before the search the largest payload is the floor's.
    CHECK(pair.client.datagrams().max_payload() == kQuicPmtuFloor - kQuicShortPacketOverhead - 3U);
    REQUIRE(pair.net->run_until([&] { return pair.searched(); }));
    const usize grown = pair.client.datagrams().max_payload();
    CHECK(grown == 1500U - kQuicShortPacketOverhead - 3U);
    u8 payload[kDatagram] = {};
    u64 id = 0U;
    REQUIRE(pair.client.datagrams().queue(ConstSpan<u8>(payload, grown), pair.net->now, id) == QuicDatagramError::None);
    REQUIRE(pair.net->run_until([&] { return pair.server.datagrams().held() == 1U; }));
    ConstSpan<u8> held;
    REQUIRE(pair.server.datagrams().peek(held));
    CHECK(held.size() == grown);

    // The path falls to 1300: what is queued at the old size is lost on the path or, once the black hole is found,
    // dropped unsent; DATAGRAM frames then take the new size.
    for (Path& path : pair.net->path)
    {
        path.mtu = 1300U;
    }
    for (usize index = 0U; index < 2U; ++index)
    {
        REQUIRE(pair.client.datagrams().queue(ConstSpan<u8>(payload, grown), pair.net->now, id) ==
                QuicDatagramError::None);
    }
    Bulk bulk{pair.client, pair.server, 1U << 20U};
    const u64 fell = pair.net->now;
    REQUIRE(pair.net->run_until(
        [&]
        {
            static_cast<void>(bulk.step());
            return pair.client.path_mtu().counters().black_holes != 0U;
        }));
    CHECK(pair.net->now - fell <= kIdleFallFoundNs);
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }, 600U * kSecond));
    CHECK(pair.client.path_mtu().counters().black_holes == 1U);
    CHECK(pair.client.path_mtu().size() == 1300U);
    CHECK(pair.client.datagrams().max_payload() == 1300U - kQuicShortPacketOverhead - 3U);
    CHECK(pair.client.datagrams().queued() == 0U);
    const QuicDatagramCounters& counters = pair.client.datagrams().counters();
    CHECK(counters.sent + counters.oversized == 3U);
    CHECK(pair.server.datagrams().held() == 1U); // only the first arrived
}

TEST_CASE("QUIC PMTU: datagrams too large for a canary's floor send it as a PING, and a datagram-only flow's black "
          "hole is found",
          "[net][net-path][quic-pmtu][quic-datagram]")
{
    // The largest DATAGRAM frames, which never split, and nothing else; the peer sends only acknowledgements. The path
    // falls to 1300 bytes: three datagrams, then a pause past a probe timeout, whose probes' acknowledgement declares
    // them lost and starts a suspicion. Then a datagram every 30 ms, and a canary owed after each three.
    Pair pair(1500U);
    pair.confirm();
    REQUIRE(pair.net->run_until([&] { return pair.searched(); }));
    for (Path& path : pair.net->path)
    {
        path.mtu = 1300U;
    }
    u8 payload[kDatagram] = {};
    const auto queue = [&]
    {
        u64 id = 0U;
        const usize size = pair.client.datagrams().max_payload();
        REQUIRE(pair.client.datagrams().queue(ConstSpan<u8>(payload, size), pair.net->now, id) ==
                QuicDatagramError::None);
    };
    const u64 fell = pair.net->now;
    for (u64 at = fell; at < fell + 90U * kMs; at += 30U * kMs)
    {
        queue();
        pair.net->advance(at + 30U * kMs);
    }
    pair.net->advance(fell + 400U * kMs);
    REQUIRE(pair.client.path_mtu().counters().black_holes == 0U);
    const u64 resumed = pair.net->now;
    usize held_most = 0U;
    for (u64 at = resumed; pair.client.path_mtu().counters().black_holes == 0U && at - resumed < 2U * kSecond;
         at += kMs)
    {
        if ((at - resumed) % (30U * kMs) == 0U)
        {
            queue();
        }
        pair.net->advance(at);
        held_most = (pair.client.datagrams().queued() > held_most) ? pair.client.datagrams().queued() : held_most;
    }
    INFO("found " << (pair.net->now - resumed) / kMs << " ms after the datagrams resumed");
    CHECK(pair.client.path_mtu().counters().black_holes == 1U);
    CHECK(pair.net->now - resumed <= kCanaryFallFoundNs);
    CHECK(held_most <= 1U); // no datagram waited for a canary
    CHECK(pair.client.path_mtu().size() == kQuicPmtuFloor);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC PMTU: large packets alone, sent more often than a probe timeout, find a black hole from the silence "
          "before them",
          "[net][net-path][quic-pmtu][quic-datagram]")
{
    // The path falls to 1300 bytes under a datagram every 30 ms and nothing else: nothing is acknowledged, and each
    // datagram arms the probe timeout again before it fires, so no loss is ever declared. The silence past a probe
    // timeout asks for a canary instead, and no probe timeout fires. A 1400-byte stream write every 30 ms is found
    // sooner, by the server's own probe timeout where one fires, else by the silence (kServerProbeFallFoundNs). The
    // server probes once it has a PING outstanding whose acknowledgement rides the client's next write, which the path
    // drops: on the even seeds it sends one kServerPingNs after the fall (a receiver PINGs only once a round trip, so
    // no seed leaves one outstanding by chance), and both ways are taken by construction. A silence asks at most once
    // a probe timeout, each answered by a canary before the next: with both ends asking for their acknowledgements
    // the timeout is 51 ms against 66 (a quarter-RTT delay asked in place of 25 ms), under two of the 30 ms sends,
    // so after a canary the silence asks again where a suspicion would (3 silences against 1, found at 339 ms
    // against 369, seed 0's datagrams, 2026-12-06).
    usize probed_streams = 0U;
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        for (usize arm = 0U; arm < 4U; ++arm)
        {
            const bool stream = (arm % 2U) != 0U;
            const bool asked = arm >= 2U;
            INFO("seed " << seed << ", " << (stream ? "stream writes" : "datagrams") << ", "
                         << (asked ? "asking" : "not asking"));
            Pair pair(1500U, [asked](QuicSide, QuicConnectionConfig& config) { config.ack_frequency = asked; }, seed);
            pair.confirm();
            // A transfer first, so the window holds the 2 s of packets that follow.
            Bulk bulk{pair.client, pair.server, 1U << 19U};
            REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
            for (Path& path : pair.net->path)
            {
                path.mtu = 1300U;
            }
            u8 payload[kDatagram] = {};
            const auto send = [&]
            {
                if (stream)
                {
                    bulk.total += 1400U;
                    return;
                }
                u64 id = 0U;
                const usize size = pair.client.datagrams().max_payload();
                REQUIRE(pair.client.datagrams().queue(ConstSpan<u8>(payload, size), pair.net->now, id) ==
                        QuicDatagramError::None);
            };
            const u64 fell = pair.net->now;
            const u64 period = pair.client.recovery().probe_period_ns(QuicSpace::Application);
            Floors canaries(0U);
            pair.net->filter = &canaries;
            u64 silences = 0U;
            u64 silent_ns = kNeverNs; // the last silence, the canaries sent by then and the closest two silences
            usize answered = 0U;
            usize unanswered = 0U;
            u64 closest = kNeverNs;
            const bool pinged = stream && (seed % 2U) == 0U;
            usize held_most = 0U;
            u32 probe_timeouts = 0U;
            bool server_probed = false;
            for (u64 at = fell; pair.client.path_mtu().counters().black_holes == 0U && at - fell < 2U * kSecond;
                 at += kMs)
            {
                if ((at - fell) % (30U * kMs) == 0U)
                {
                    send();
                }
                if (pinged && at == fell + kServerPingNs)
                {
                    pair.server.ping();
                }
                static_cast<void>(bulk.step());
                pair.net->advance(at);
                const usize queued = pair.client.datagrams().queued();
                held_most = (queued > held_most) ? queued : held_most;
                const u32 count = pair.client.recovery().pto_count();
                probe_timeouts = (count > probe_timeouts) ? count : probe_timeouts;
                server_probed = server_probed || pair.server.recovery().pto_count() != 0U;
                if (pair.client.path_mtu().counters().silences != silences)
                {
                    silences = pair.client.path_mtu().counters().silences;
                    if (silent_ns != kNeverNs)
                    {
                        closest = (pair.net->now - silent_ns < closest) ? pair.net->now - silent_ns : closest;
                        unanswered += (canaries.count == answered) ? 1U : 0U;
                    }
                    silent_ns = pair.net->now;
                    answered = canaries.count;
                }
            }
            pair.net->filter = nullptr;
            INFO("found " << (pair.net->now - fell) / kMs << " ms after the fall");
            CHECK(pair.client.path_mtu().counters().black_holes == 1U);
            INFO("the server " << (server_probed ? "probed" : "did not probe"));
            CHECK(server_probed == pinged);
            u64 bound = kSilenceFallFoundNs;
            if (stream)
            {
                bound = server_probed ? kServerPingNs + kServerProbeFallFoundNs : kStreamSilenceFallFoundNs;
            }
            CHECK(pair.net->now - fell <= bound);
            probed_streams += (stream && server_probed) ? 1U : 0U;
            INFO(silences << " silences, the closest two " << closest / kMs << " ms apart, a probe timeout "
                          << period / kMs << " ms");
            CHECK((silences == 0U) == server_probed);
            if (!asked)
            {
                CHECK(silences == (server_probed ? 0U : 1U));
            }
            CHECK(unanswered == 0U);
            CHECK((closest == kNeverNs || closest > period));
            CHECK(probe_timeouts == 0U);
            CHECK(held_most <= 1U);
            CHECK(pair.client.path_mtu().size() == kQuicPmtuFloor);
            REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
    }
    // Both ways to the fall were taken: the server probed on the two seeds it pinged on, asking or not.
    CHECK(probed_streams == 4U);
}

TEST_CASE("QUIC PMTU: large packets that arrive while their acknowledgements come late are no black hole",
          "[net][net-path][quic-pmtu][quic-datagram]")
{
    // A datagram every 30 ms; the return path's delay rises from 20 to 250 ms for 600 ms. The silence asks for a
    // canary, but every large packet arrives and is acknowledged late: nothing is lost and the size stays.
    Pair pair(1500U);
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 19U};
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
    u8 payload[kDatagram] = {};
    const u64 start = pair.net->now;
    usize queued = 0U;
    for (u64 at = start; at - start < 1500U * kMs; at += kMs)
    {
        pair.net->path[1].delay_ns = (at - start >= 300U * kMs && at - start < 900U * kMs) ? 250U * kMs : 20U * kMs;
        if ((at - start) % (30U * kMs) == 0U)
        {
            u64 id = 0U;
            const usize size = pair.client.datagrams().max_payload();
            REQUIRE(pair.client.datagrams().queue(ConstSpan<u8>(payload, size), pair.net->now, id) ==
                    QuicDatagramError::None);
            ++queued;
        }
        pair.net->advance(at);
    }
    pair.net->advance(pair.net->now + kSecond);
    CHECK(pair.client.path_mtu().counters().black_holes == 0U);
    CHECK(pair.client.path_mtu().size() == 1500U);
    // Every one arrived (the server's ring, which nothing reads here, held what fit).
    const QuicDatagramCounters& arrived = pair.server.datagrams().counters();
    CHECK(arrived.received + arrived.dropped == queued);
    CHECK(pair.client.datagrams().counters().oversized == 0U);
    CHECK(pair.net->dropped[0] == 0U);
    CHECK(pair.client.congestion().state().reductions == 0U);
    CHECK(pair.client.path_mtu().counters().silences == 2U); // a canary a probe timeout while they were late
}

TEST_CASE("QUIC PMTU: an IPv6 path's base, and no probes without discovery", "[net][net-path][quic-pmtu]")
{
    for (const usize mtu : {1232U, 1210U})
    {
        INFO("path " << mtu);
        // What QuicHost sets toward an IPv6 peer.
        Pair pair(mtu,
                  [](QuicSide, QuicConnectionConfig& config) { config.base_datagram_bytes = kQuicIpv6BaseDatagram; });
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 18U};
        const auto settled = [&]
        {
            const QuicPmtuState state = pair.client.path_mtu().state();
            return state == QuicPmtuState::SearchComplete || state == QuicPmtuState::Error;
        };
        REQUIRE(pair.net->run_until([&] { return bulk.step() && settled(); }));
        pair.net->advance(pair.net->now + 10U * kSecond);
        if (mtu == kQuicIpv6BaseDatagram)
        {
            CHECK(pair.client.path_mtu().size() == kQuicIpv6BaseDatagram);
            CHECK(pair.client.path_mtu().state() == QuicPmtuState::SearchComplete);
        }
        else
        {
            CHECK(pair.client.path_mtu().size() == kQuicPmtuFloor); // under IPv6's floor: QUIC's
            CHECK(pair.client.path_mtu().state() == QuicPmtuState::Error);
        }
    }
    Pair pair(1500U,
              [](QuicSide side, QuicConnectionConfig& config)
              {
                  config.path_mtu_discovery = false;
                  config.base_datagram_bytes = (side == QuicSide::Server) ? 1300U : kQuicPmtuFloor; // a known path
              });
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    CHECK(pair.client.counters().path_probes == 0U);
    CHECK(pair.server.counters().path_probes == 0U);
    CHECK(pair.net->largest[0] == kQuicPmtuFloor);
    CHECK(pair.net->largest[1] > kQuicPmtuFloor); // the base the server's configuration knows, from its handshake on
    CHECK(pair.net->largest[1] <= 1300U);
    CHECK(pair.client.path_mtu().state() == QuicPmtuState::Disabled);

    // A base outside 1200 to max_datagram_bytes is refused.
    QuicConnectionConfig over = path_config(QuicSide::Client, pair.identity, 0U);
    over.base_datagram_bytes = kCeiling + 1U;
    CHECK_FALSE(QuicConnection(pair.allocator, over).ready());
    over.base_datagram_bytes = 1199U;
    CHECK_FALSE(QuicConnection(pair.allocator, over).ready());
}

TEST_CASE("QUIC PMTU: a hop's Packet Too Big messages find its MTU in one probe and a fall without a black hole",
          "[net][net-path][quic-pmtu]")
{
    Pair pair(1300U);
    for (Path& path : pair.net->path)
    {
        path.too_big_quote = 64U;
    }
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 19U};
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
    for (QuicConnection* const end : {&pair.client, &pair.server})
    {
        CHECK(end->path_mtu().size() == 1300U);
        CHECK(end->path_mtu().counters().hints == 1U);
        CHECK(end->path_mtu().counters().probes_sent == 2U); // the ceiling, then the hop's limit
    }
    CHECK(pair.net->too_big_matched[0] == pair.net->too_big[0]);
    bulk.total += 1U << 20U;
    const u64 midway = bulk.read + (1U << 18U);
    REQUIRE(pair.net->run_until([&] { return bulk.read >= midway || bulk.step(); }));
    for (Path& path : pair.net->path)
    {
        path.mtu = 1250U; // a route change the hop reports
    }
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }, 60U * kSecond));
    CHECK(pair.client.path_mtu().size() == 1250U);
    CHECK(pair.client.path_mtu().counters().black_holes == 0U);
    CHECK(pair.client.path_mtu().counters().hints >= 2U);
    CHECK(pair.net->too_big_matched[0] == pair.net->too_big[0]);
    CHECK(bulk.read == bulk.total);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC PMTU: Packet Too Big messages that quote no unacknowledged packet change nothing",
          "[net][net-path][quic-pmtu]")
{
    // The client's last large datagram as sent.
    struct Keep final : Filter
    {
        bool drop(usize from, ConstSpan<u8> datagram) override
        {
            if (from == 0U && datagram.size() > kQuicPmtuFloor)
            {
                std::memcpy(last, datagram.data(), datagram.size());
                bytes = datagram.size();
            }
            return false;
        }
        u8 last[kDatagram] = {};
        usize bytes = 0U;
    } keep;
    Pair pair(1500U);
    pair.net->filter = &keep;
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.step() && pair.searched(); }));
    pair.net->advance(pair.net->now + kSecond); // every acknowledgement arrives
    REQUIRE(keep.bytes > kQuicPmtuFloor);
    QuicConnection& client = pair.client;
    const usize id_bytes = client.peer_cid().size();
    REQUIRE(id_bytes != 0U);
    const QuicPmtuCounters before = client.path_mtu().counters();
    const u64 now = pair.net->now;
    const ConstSpan<u8> sent(keep.last, keep.bytes);
    CHECK_FALSE(client.path_too_big(sent.first(48U), 1300U, now)); // acknowledged
    u8 forged[48] = {};
    std::memcpy(forged, keep.last, sizeof(forged));
    forged[1U + id_bytes] ^= 0x01U; // the peer's ID and a guessed packet tag
    CHECK_FALSE(client.path_too_big(ConstSpan<u8>(forged, sizeof(forged)), 1300U, now));
    forged[1U + id_bytes] ^= 0x01U;
    forged[1] ^= 0x80U; // another connection ID
    CHECK_FALSE(client.path_too_big(ConstSpan<u8>(forged, sizeof(forged)), 1300U, now));
    forged[1] ^= 0x80U;
    forged[0] |= 0x80U; // a long header
    CHECK_FALSE(client.path_too_big(ConstSpan<u8>(forged, sizeof(forged)), 1300U, now));
    CHECK_FALSE(client.path_too_big(sent.first(id_bytes + 4U), 1300U, now)); // too short for its tag
    CHECK(client.path_mtu().size() == 1500U);
    CHECK(client.path_mtu().counters().hints == before.hints);
    CHECK(client.path_mtu().counters().hints_ignored == before.hints_ignored);

    // A datagram still in flight is matched: under a limit it fits, inconsistent; under a smaller one, used.
    bulk.total += 1U << 16U;
    static_cast<void>(bulk.step());
    u8 out[kDatagram];
    usize size = 0U;
    for (usize guard = 0U; guard < 8U && size <= kQuicPmtuFloor; ++guard)
    {
        size = client.send(Span<u8>(out, sizeof(out)), now);
    }
    REQUIRE(size > kQuicPmtuFloor);
    // A report that arrived on another path, another socket or from another address, says nothing of this one.
    const QuicPath active = client.path();
    CHECK_FALSE(client.path_too_big(QuicPath{active.socket + 1U, active.peer}, ConstSpan<u8>(out, 64U), 1300U, now));
    CHECK_FALSE(client.path_too_big(QuicPath{active.socket, kClientPeer}, ConstSpan<u8>(out, 64U), 1300U, now));
    CHECK(client.path_mtu().counters().hints == before.hints);
    CHECK(client.path_too_big(ConstSpan<u8>(out, 64U), static_cast<u32>(size), now));
    CHECK(client.path_mtu().counters().hints_ignored == before.hints_ignored + 1U);
    CHECK(client.path_mtu().size() == 1500U);
    CHECK(client.path_too_big(ConstSpan<u8>(out, 64U), 1300U, now));
    CHECK(client.path_mtu().counters().hints == before.hints + 1U);
    CHECK(client.path_mtu().size() == kQuicPmtuFloor);
}
