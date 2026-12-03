// crd-fuzz-net-quic-pmtu: QUIC's path MTU search of crd-net (NET-PATH; docs/design/network-foundation.md#pmtu) under
// the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: operations of two bytes, an operation (its low three bits the kind, the rest a parameter) and a parameter,
// on one search: probes asked for (busy or not) and sent or not, probes acknowledged or lost (the ones in flight, or
// any size: stale, spurious and forged settlements), other packets of any size sent, or of any send time acknowledged
// or lost,
// loss detections ended on a round trip of up to 31 ms, ceilings lowered, Packet Too Big hints of any limit, time and
// new paths of any base, ceiling and discovery.
//
// Oracles. The size stays within the floor and the ceiling, and the ceiling never rises. Only an acknowledgement
// raises the size, and only to the size it proves; only a black hole, a hint or a lower ceiling lowers it, the first
// two to the floor. A probe names a size above the size and within the ceiling, never while one is in flight, and none
// without discovery; nothing is probed or found in Disabled. Counters only rise. A Packet Too Big hint is used exactly
// when discovery runs and its limit lies between the base and the datagram quoted; it never raises the size, and lowers
// it only to the floor and only for a limit under the size in use. A canary is asked for only while the size is
// above the floor and the search raised it, and never after a datagram of the floor until three larger ones left. A
// silence starts exactly when a large packet leaves more than its probe timeout after the first large one that no
// acknowledgement, fall, lower ceiling or canary followed, on a raised size, and holds the canaries until one of those
// ends it.
#include <crd/fuzz/harness.hpp>
#include <crd/net/quic_pmtu.hpp>

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using namespace crd::net;

struct World
{
    QuicPathMtu pmtu;
    u32 ceiling = kQuicPmtuFloor;
    u32 base = kQuicPmtuFloor; // the search's base as start() and limit() leave it
    u32 flight = 0U;           // the probe sent and not settled, 0 for none
    u64 now = 0U;
    u32 large_run = 0U; // the larger packets sent since the last of the floor or less
    u64 unheard = kNeverNs; // the silence model: its first large packet, and whether it holds the canaries
    bool silent = false;
    QuicPmtuCounters counters;

    void heard() noexcept
    {
        unheard = kNeverNs;
        silent = false;
    }
};

[[nodiscard]] u32 size_of(u8 p) noexcept
{
    return kQuicPmtuFloor + (u32{p} * 37U); // 1200 to 10635
}

void check(const World& w)
{
    const QuicPathMtu& pmtu = w.pmtu;
    CRD_FUZZ_REQUIRE(pmtu.size() >= kQuicPmtuFloor && pmtu.size() <= pmtu.ceiling());
    CRD_FUZZ_REQUIRE(pmtu.ceiling() <= w.ceiling);
    if (pmtu.canary())
    {
        CRD_FUZZ_REQUIRE(pmtu.size() > kQuicPmtuFloor && w.large_run >= kQuicPmtuCanaryAfter);
        CRD_FUZZ_REQUIRE(pmtu.state() == QuicPmtuState::Searching || pmtu.state() == QuicPmtuState::SearchComplete);
    }
    if (w.silent && w.large_run >= kQuicPmtuCanaryAfter)
    {
        CRD_FUZZ_REQUIRE(pmtu.canary());
    }
    const QuicPmtuCounters& c = pmtu.counters();
    CRD_FUZZ_REQUIRE(c.probes_sent >= w.counters.probes_sent && c.probes_acked >= w.counters.probes_acked &&
                     c.probes_lost >= w.counters.probes_lost && c.black_holes >= w.counters.black_holes &&
                     c.hints >= w.counters.hints && c.hints_ignored >= w.counters.hints_ignored &&
                     c.silences >= w.counters.silences);
}

void settle_probe(World& w, u32 bytes, bool acked)
{
    const u32 before = w.pmtu.size();
    w.flight = (bytes == w.flight) ? 0U : w.flight;
    if (acked)
    {
        w.pmtu.on_probe_acked(bytes, w.now);
        w.heard();
        // An acknowledgement raises the size to what it proves, or leaves it.
        CRD_FUZZ_REQUIRE(w.pmtu.size() == before || (w.pmtu.size() == bytes && bytes > before));
    }
    else
    {
        w.pmtu.on_probe_lost(bytes, w.now);
        CRD_FUZZ_REQUIRE(w.pmtu.size() == before); // a lost probe lowers nothing
    }
}

void run(World& w, u8 op, u8 p)
{
    const u8 q = static_cast<u8>(op >> 3U);
    const u32 before = w.pmtu.size();
    const QuicPmtuState state = w.pmtu.state();
    switch (op & 7U)
    {
        case 0U:
        {
            if ((q & 4U) != 0U)
            {
                // An ack-eliciting packet of any size left, its probe timeout 1 to 28 ms.
                const u32 bytes = ((p & 1U) != 0U) ? kQuicPmtuFloor - (p >> 1U) : size_of(p);
                const u64 period = (u64{q & 3U} * 8U + 1U + (u64{q} >> 3U)) * 1000000U;
                w.pmtu.on_sent(bytes, w.now, period);
                CRD_FUZZ_REQUIRE(w.pmtu.size() == before && w.pmtu.state() == state);
                w.large_run = (bytes <= kQuicPmtuFloor) ? 0U : w.large_run + 1U;
                const bool raised = (state == QuicPmtuState::Searching || state == QuicPmtuState::SearchComplete) &&
                                    before > kQuicPmtuFloor;
                const bool starts = bytes > kQuicPmtuFloor && w.unheard != kNeverNs && !w.silent && raised &&
                                    w.now - w.unheard > period;
                w.unheard = (bytes > kQuicPmtuFloor && w.unheard == kNeverNs) ? w.now : w.unheard;
                w.silent = w.silent || starts;
                if (bytes <= kQuicPmtuFloor && w.silent)
                {
                    w.heard(); // the canary left: the next waits a probe timeout again
                }
                CRD_FUZZ_REQUIRE(w.pmtu.counters().silences == w.counters.silences + (starts ? 1U : 0U));
                break;
            }
            // `busy` is read only when the raise timer is due: otherwise either answer leaves the same search.
            const bool due = w.pmtu.raise_due(w.now);
            QuicPathMtu other = w.pmtu;
            const u32 probe = w.pmtu.probe(w.now, (q & 1U) != 0U);
            const u32 other_probe = other.probe(w.now, (q & 1U) == 0U);
            CRD_FUZZ_REQUIRE(due || (other_probe == probe && other.state() == w.pmtu.state()));
            CRD_FUZZ_REQUIRE(w.pmtu.size() == before);
            if (probe == 0U)
            {
                break;
            }
            CRD_FUZZ_REQUIRE(w.flight == 0U && w.pmtu.state() != QuicPmtuState::Disabled);
            CRD_FUZZ_REQUIRE(probe > w.pmtu.size() && probe <= w.pmtu.ceiling());
            if ((q & 2U) != 0U)
            {
                w.pmtu.on_probe_sent(probe);
                w.flight = probe;
            }
            break;
        }
        case 1U:
            settle_probe(w, ((q & 1U) != 0U && w.flight != 0U) ? w.flight : size_of(p), true);
            break;
        case 2U:
            settle_probe(w, ((q & 1U) != 0U && w.flight != 0U) ? w.flight : size_of(p), false);
            break;
        case 3U:
        case 4U:
        {
            // A packet sent `q` milliseconds back (or now), of any size.
            const u64 back_ns = u64{q} * 1000000U;
            const u64 sent_ns = (w.now > back_ns) ? w.now - back_ns : 0U;
            const u32 bytes = ((p & 1U) != 0U) ? kQuicPmtuFloor - (p >> 1U) : size_of(p);
            if ((op & 7U) == 3U)
            {
                w.pmtu.on_acked(sent_ns, bytes);
                w.heard();
            }
            else
            {
                w.pmtu.on_lost(sent_ns, bytes);
            }
            CRD_FUZZ_REQUIRE(w.pmtu.size() == before && w.pmtu.state() == state);
            break;
        }
        case 5U:
        {
            // On a round trip of up to 31 ms.
            const bool black = w.pmtu.end_detection(w.now, u64{q} * 1000000U);
            if (black)
            {
                CRD_FUZZ_REQUIRE(w.pmtu.size() == kQuicPmtuFloor && before > kQuicPmtuFloor);
                CRD_FUZZ_REQUIRE(state == QuicPmtuState::Searching || state == QuicPmtuState::SearchComplete);
                CRD_FUZZ_REQUIRE(w.pmtu.counters().black_holes == w.counters.black_holes + 1U);
                w.heard();
            }
            else
            {
                CRD_FUZZ_REQUIRE(w.pmtu.size() == before && w.pmtu.state() == state);
            }
            break;
        }
        case 6U:
        {
            const u32 bound = size_of(p);
            w.pmtu.limit(bound);
            w.ceiling = w.pmtu.ceiling();
            w.base = (w.base < w.ceiling) ? w.base : w.ceiling;
            CRD_FUZZ_REQUIRE(w.pmtu.size() == ((before < bound) ? before : bound));
            if (bound < before)
            {
                w.heard();
            }
            break;
        }
        default:
            if ((q & 16U) != 0U)
            {
                w = World{};
                const u32 ceiling = size_of(p);
                const u32 base = ((q & 1U) != 0U) ? kQuicIpv6BaseDatagram : size_of(static_cast<u8>(p >> (q & 7U)));
                w.pmtu.start(base, ceiling, (q & 2U) == 0U);
                w.ceiling = w.pmtu.ceiling();
                w.base = (base < ceiling) ? base : ceiling;
                CRD_FUZZ_REQUIRE(w.ceiling == ceiling);
                CRD_FUZZ_REQUIRE((w.pmtu.state() == QuicPmtuState::Disabled) ==
                                 ((q & 2U) != 0U || ceiling == kQuicPmtuFloor));
                CRD_FUZZ_REQUIRE(w.pmtu.state() == QuicPmtuState::Disabled || w.pmtu.size() == kQuicPmtuFloor);
            }
            else if ((q & 8U) != 0U)
            {
                // A Packet Too Big hint quoting the probe in flight or a datagram of the size in use, its limit any
                // size (under the floor too).
                const u32 quoted = ((q & 1U) != 0U && w.flight != 0U) ? w.flight : before;
                const u32 limit = ((q & 2U) != 0U) ? kQuicPmtuFloor - 1U - (p & 7U) : size_of(p) - ((q >> 2U) & 1U);
                const QuicPmtuCounters held = w.pmtu.counters();
                const bool used = w.pmtu.on_too_big(quoted, limit, w.now);
                CRD_FUZZ_REQUIRE(used == (state != QuicPmtuState::Disabled && limit >= w.base && limit < quoted));
                CRD_FUZZ_REQUIRE(w.pmtu.counters().hints + w.pmtu.counters().hints_ignored ==
                                 held.hints + held.hints_ignored + 1U);
                if (!used || limit >= before)
                {
                    CRD_FUZZ_REQUIRE(w.pmtu.size() == before); // only lowers, and only under the size in use
                }
                else
                {
                    CRD_FUZZ_REQUIRE(w.pmtu.size() == kQuicPmtuFloor);
                    w.heard();
                }
                w.flight = (w.flight > limit && used) ? 0U : w.flight;
            }
            else
            {
                w.now += (u64{p} << (2U * (q & 7U))) * 1000000U; // up to an hour: the raise timer passes
            }
            break;
    }
    if (w.pmtu.state() == QuicPmtuState::Disabled)
    {
        CRD_FUZZ_REQUIRE(w.pmtu.probe(w.now, true) == 0U);
    }
    check(w);
    w.counters = w.pmtu.counters();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size > crd::fuzz::kMaxInputBytes)
    {
        return 0;
    }
    World w;
    check(w);
    for (usize at = 0U; at + 1U < size; at += 2U)
    {
        run(w, data[at], data[at + 1U]);
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    usize at = 0U;
    const auto put = [&](u8* into, u8 op, u8 p)
    {
        into[at++] = op;
        into[at++] = p;
    };
    // A search on a 1500-byte ceiling: probes asked and sent, the ceiling lost three times, halving acknowledged.
    u8 search[2U * 16U];
    put(search, 0xA7U, 0x08U); // start: base 1200, ceiling 1496, discovery
    for (u8 i = 0U; i < 3U; ++i)
    {
        put(search, 0x10U, 0x00U); // probe, sent
        put(search, 0x0AU, 0x00U); // the one in flight lost
    }
    put(search, 0x10U, 0x00U);
    put(search, 0x09U, 0x00U); // acknowledged
    put(search, 0x10U, 0x00U);
    put(search, 0x09U, 0x00U);
    put(search, 0x3FU, 0xFFU); // time: past the raise timer
    put(search, 0x18U, 0x00U); // probe asked busy
    put(search, 0x0EU, 0x04U); // the ceiling lowered
    put(search, 0x00U, 0x00U);
    put(search, 0x05U, 0x00U);
    sink.add("search-and-limit", search, at);
    // A black hole after a search: three detections of large losses with no large acknowledgement.
    u8 hole[2U * 14U];
    at = 0U;
    put(hole, 0x8FU, 0x0AU); // start: IPv6 base, ceiling 1570, discovery
    put(hole, 0x10U, 0x00U);
    put(hole, 0x09U, 0x00U); // the base
    put(hole, 0x10U, 0x00U);
    put(hole, 0x09U, 0x00U); // the ceiling
    put(hole, 0x03U, 0x08U); // the next packet, 1496 bytes, acknowledged
    for (u8 i = 0U; i < 3U; ++i)
    {
        put(hole, 0x04U, 0x08U); // the next lost
        put(hole, 0x05U, 0x00U); // a detection ends
    }
    put(hole, 0x10U, 0x00U);
    put(hole, 0x0CU, 0x01U); // an older packet of 1200 lost
    sink.add("black-hole", hole, at);
    // Canaries: a suspicion held while large packets and one of the floor leave, a smaller acknowledgement that clears
    // nothing, then a black hole.
    u8 canary[2U * 15U];
    at = 0U;
    put(canary, 0xA7U, 0x08U); // start: base 1200, ceiling 1496, discovery
    put(canary, 0x10U, 0x00U);
    put(canary, 0x09U, 0x00U); // the ceiling
    put(canary, 0x04U, 0x08U); // a 1496-byte packet lost
    put(canary, 0x05U, 0x00U); // a suspect detection
    for (u8 i = 0U; i < 3U; ++i)
    {
        put(canary, 0x20U, 0x08U); // a 1496-byte packet sent
    }
    put(canary, 0x20U, 0x01U); // the canary, 1200 bytes
    put(canary, 0x03U, 0x02U); // a 1274-byte packet acknowledged: it clears nothing
    put(canary, 0x07U, 0x28U); // 40 ms on
    put(canary, 0x04U, 0x08U);
    put(canary, 0x05U, 0x00U);
    put(canary, 0x04U, 0x08U);
    put(canary, 0x2DU, 0x00U); // a detection on a 5 ms round trip: the black hole
    sink.add("canary", canary, at);
    // Silences: large packets alone past a 1 ms probe timeout, canaries held until one of the floor leaves; a second
    // silence ended by an acknowledgement; then large packets within a 25 ms timeout, which start none.
    u8 silence[2U * 16U];
    at = 0U;
    put(silence, 0xA7U, 0x08U); // start: base 1200, ceiling 1496, discovery
    put(silence, 0x10U, 0x00U);
    put(silence, 0x09U, 0x00U); // the ceiling
    put(silence, 0x20U, 0x08U); // a 1496-byte packet, the first unheard
    put(silence, 0x07U, 0x02U); // 2 ms on
    for (u8 i = 0U; i < 3U; ++i)
    {
        put(silence, 0x20U, 0x08U); // the silence, then the canary asked for
    }
    put(silence, 0x20U, 0x01U); // the canary, 1200 bytes
    put(silence, 0x20U, 0x08U);
    put(silence, 0x07U, 0x02U);
    put(silence, 0x20U, 0x08U); // a second silence
    put(silence, 0x03U, 0x08U); // a 1496-byte packet acknowledged: it ends
    put(silence, 0x38U, 0x08U); // probe timeout 25 ms
    put(silence, 0x07U, 0x02U);
    put(silence, 0x38U, 0x08U); // 2 ms on: no silence
    sink.add("silence", silence, at);
    // No discovery: nothing probes, nothing finds a black hole.
    u8 off[2U * 6U];
    at = 0U;
    put(off, 0x97U, 0x0AU); // start without discovery, base 1274
    put(off, 0xB7U, 0x0AU); // again, base 1200
    put(off, 0x10U, 0x00U);
    put(off, 0x04U, 0x08U);
    put(off, 0x05U, 0x00U);
    put(off, 0x0EU, 0x00U); // the ceiling to the floor
    sink.add("no-discovery", off, at);
    // Packet Too Big hints: one for the probe in flight, the limit probed next; one under the size found; one ignored.
    u8 hints[2U * 9U];
    at = 0U;
    put(hints, 0xA7U, 0x08U); // start: base 1200, ceiling 1496, discovery
    put(hints, 0x10U, 0x00U); // the ceiling probed
    put(hints, 0x4FU, 0x05U); // a hint quoting it: 1385 bytes
    put(hints, 0x10U, 0x00U); // 1385 probed
    put(hints, 0x09U, 0x00U); // and acknowledged
    put(hints, 0x47U, 0x02U); // a hint quoting a datagram of 1385: 1274 bytes
    put(hints, 0x10U, 0x00U);
    put(hints, 0x09U, 0x00U); // 1274 found
    put(hints, 0x57U, 0x03U); // a hint under the floor
    sink.add("too-big", hints, at);
}
