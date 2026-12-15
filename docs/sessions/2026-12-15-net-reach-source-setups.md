# 2026-12-15: NET-REACH, one source cannot hold every TURN connection slot

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 11](../design/network-foundation.md#turn-host).
Follows [a client's end drains what it is owed](2026-12-15-net-reach-stream-drain.md).

- **CI:** 49399653981's macos-x64-debug failed the UDP fine-wait case: shortest waits 665 and 643 us beside a
  nanosleep() reference of 352 us, bound 654 us; neither the case nor `native_socket.hpp` changed since macOS's last
  pass. By a rule set before any macOS value of it, the reference is now a bare timer of the kind the waits sleep on:
  on macOS an `EVFILT_TIMER` of `NOTE_NSECONDS | NOTE_CRITICAL` on the case's own kqueue (Windows already timed its
  own high-resolution timer). Margin (250 us) and millisecond cap unchanged. The case reports its times on a pass
  (`WARN`, in the evidence bundle's LastTest.log), and on macOS nanosleep()'s shortest beside the kqueue one, so the
  next run tells a late timer from late waits; until it does, the new reference's teeth on macOS are unproven. Every
  other new red is the Sudan register entry; 49399653981 still runs, so nothing was dispatched.
- **Defect (T13):** any one address could hold every TCP slot, each for `stream_setup_ns` (30 s), unallocated.
- **Fix (decision 11):** a connection counts against its source (its address's /32 or /64 prefix, configurable, an
  IPv4-mapped address as IPv4) from its accept to its first allocation or its close; with `source_setups` (16)
  counted, the next is reset as it comes (`source_refused`), its slot free again. The counts sit in S2's keyed
  `ConnectionIdTable`, allocated at start. **Gap:** a connection is not counted again when its allocation ends, so a
  source with credentials that allocates and releases on each connection in turn still holds every slot. Recounting
  then, one past the cap closing as a drained one does, is the next item (a dated Remaining in the row).

## Evidence

- Cases: over loopback (one source), the third of two held connections reset as it comes, a place freed by the
  first's allocation and by the second's close; on the scripted poller, /32 and /64 by default, a mapped address as
  IPv4, a refused connection's slot reused, configured /24 and /128; the bounds (0, 33, 129 bits; a cap of 0 or past
  `kTurnMaxConnections`). Six mutants each fail a case (no bound, off by one, no unmapping, kept at allocation, kept
  at close, no prefix); the first two also fail the corpus.
- Fuzz: draws 0x80 sets `source_setups` to 1 (no committed TCP input had it). Oracles: accepted plus source_refused
  is the accepts into free slots, closed plus source_refused their FINs and resets, and no source holds more than
  `source_setups` open connections never seen allocated and not ended. Seed `tcp-source-setups`. Searches on
  linux-clang-fuzz-search (438 s each), seeds 17 and 29: 198,024 and 199,963 executions, no finding.
- win-debug: `[turn-host]` on all three arms (best, `afd`, `0`; 30 cases), `[turn]`, `[socket-poller]`,
  `[stream-poller]` and `[udp]` pass, as does the corpus (29 inputs); win-clang-cl: `[turn-host]` and the corpus.
  linux-gcc-debug: those families (73 cases), the corpus and the `crd-no-|crd-check` guards but Sudan's;
  linux-gcc-release (LTO): no warning, `[turn-host]` and the corpus pass. clang-tidy 22.1.8 clean on the changed
  sources; clang-format changes no added line. The macOS fixture passes a Darwin-stubbed `-fsyntax-only` check, and
  every file including it includes `<thread>` itself. Accept is off the per-datagram path: no board.

## Next

Count a connection again when its allocation ends (one past its source's cap drained, then a FIN), with a fuzz
oracle on the server's current allocations and one that refuses only a source at its cap. Then the first macOS run
of the kqueue reference, and the TURN client over a stream, then TLS and DTLS.
