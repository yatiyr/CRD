# 2026-12-04: NET-PATH, the 750 us host's slow-start drops traced to the drain's loss attribution

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the coarse-turn note](2026-12-04-net-path-coarse-turn.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here.
No engine change landed: the rule measured below still costs five grid rows share; closing it without that is Next 1.

**CI:** 47305814979 (0ab8434b) failed win-debug only: `diag10c: an injected DX12 removal ...` died of SIGSEGV after its
22nd assertion, so in the case's last `queue_pressure()` on the removed device or its teardown (a bound, not a cause);
win-asan and win-clang-cl passed it there, and no commit since 2570fe9c touches GPU, diagnostic or core code. Registered
as `win-debug-dx12-injected-removal-teardown-segfault` (nonreproduced); attempt 2 is running.

## Cause (per-turn and per-loss counters, removed)

- 750 us over 100 us, 1 Gbit/s, 1 MiB: 541 of 544 losses counted as a train probe's. The first (offset 125,120, sent
  at 1042.98 ms) fell in the drain of a cap doubled from 129,536 to 259,072, under the 129,536 bytes already proven; a
  drain takes any loss as its own and the taught period every loss sent before its detection. 186 drops came with no
  reduction as slow start grew the window from 1.36 to 1.64 MB, 152 more before the first reduction.
- 500 us: 305 of 309 the probe's, 78 unreduced (a one-datagram drain at 72,128 lost at 67,712).

## Arms (one build, switches removed)

The rule: a drain's loss short of the length before the growth is congestion, its ceiling that length (without it the
jittered 60 Hz row re-grew to an unproven 376,832 and lost 92 unreduced).
- Executor case, HEAD against the rule: 750 us 544 to 334 drops (the 50 us host on that path: 344); 500 us 309 to 252
  at 123.1 to 120.3 MB/s (HEAD's 78 unreduced drops; the 50 us host moves 120.2); jittered 500 us 239 both; 60 Hz 218
  to 102 (11.90 to 11.77 MB/s), 213 to 141 (11.53 to 11.68), jittered 172 to 166; Prague 60 Hz 169 to 95.
- Grid (400 rows): share 3,261,711 to 3,261,123, drops 288,669 to 286,092; five rows lose over 0.1 point, each with
  fewer drops and unreduced losses: NewReno 1 Gbit/s, 100 us, 1 ms, 128 KiB 94.81% to 92.28% (740 to 492; 444 to 4
  unreduced), CUBIC there 99.04 to 98.71 (674 to 459), NewReno 100 Mbit/s, 20 ms, 1 ms, 128 KiB 92.93 to 91.22 (992
  to 842), CUBIC there 96.44 to 95.69 (1,476 to 1,140), NewReno 100 Mbit/s, 10 ms, 1 ms, 64 KiB 89.89 to 89.40.
- Short losses in the taught period as congestion too: 12 rows lose over 0.1 point (NewReno 1 Gbit/s, 20 ms, 1 ms,
  512 KiB 92.59% to 86.56%). Rejected. An oracle (each 1 Gbit/s polled row's drops at most the 50 us host's on its
  path) is red on HEAD and green with the rule; it lands with it.
- Found on HEAD: that 20 ms grid row's slow start holds 36.3 MB at its first 98 losses and 39.9 MB on (a 5 MB path),
  each turn's losses taken as probes; merged into the slow-start window item.

## Next

1. CI: 47305814979 attempt 2, 47342913403, 47347853707, the first run with 6706bc9c, 0d249bac or 77834d36, this push.
2. The drain rule without the five rows' share loss (a rate loss told from a depth loss by the round's delivery rate).
3. The slow-start window held to the flight a burst leaves; then the carried items in the row.
