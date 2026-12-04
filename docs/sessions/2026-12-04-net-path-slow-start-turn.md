# 2026-12-04: NET-PATH, the 750 us host's slow-start drops traced to the drain's loss attribution

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the coarse-turn note](2026-12-04-net-path-coarse-turn.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here.
No engine change landed: the fix measured below trades grid share for drops, which is the operator's call.

## CI

47305814979 (0ab8434b) failed one job: win-debug's `diag10c: an injected DX12 removal abandons the pending steps and
the depth reads as lost` died of SIGSEGV after its 22nd assertion (the case's tail: the last `queue_pressure()` on the
removed device or the teardown). win-asan and win-clang-cl passed it in the same run, and no commit since 2570fe9c
touches GPU, diagnostic or core code. Registered as `win-debug-dx12-injected-removal-teardown-segfault`
(nonreproduced); the job's attempt 2 is running. 47342913403 (5ce9fdf1) is queued, 47347853707 (6b656a46) pending.

## Cause (traced with per-turn and per-loss counters, removed)

- 750 us over 100 us, 1 Gbit/s, 1 MiB: 541 of the 544 losses counted as a train probe's. The first (offset 125,120 of
  its train, sent at 1042.98 ms) fell in the drain of a cap doubled from 129,536 to 259,072, under the 129,536 bytes the
  trains had proven; a drain takes any loss as its own, and the taught period then took every loss sent before its
  detection. 186 drops came with no reduction while slow start grew the window from 1.36 to 1.64 MB; 152 more fell
  before the first reduction, then two avoidance episodes (115 and 91).
- 500 us: 305 of 309 the probe's, 78 without a reduction (a one-datagram drain at 72,128 lost at 67,712).

## Arms (one build, switches removed)

The drain rule: a drain's loss short of the length before the growth is congestion, and its ceiling is that length (the
length the drain judged was never proven; without it the 60 Hz jittered row re-grew to 376,832 and lost 92 unreduced).

- Executor case, HEAD against the rule: 750 us 544 to 334 drops (the 50 us host on that path: 344); 500 us 309 to
  252 (123.1 to 120.3 MB/s: HEAD's 78 unreduced drops; the 50 us host moves 120.2); jittered 500 us 239 both; 60 Hz
  218 to 102, 213 to 141, jittered 172 to 166; Prague 60 Hz 169 to 95; every rate within 1.1%.
- Grid (400 rows): share 3,261,711 to 3,261,123, drops 288,669 to 286,092. Five rows lose over 0.1 point, each with
  fewer drops and fewer unreduced losses: NewReno 1 Gbit/s, 100 us, 1 ms, 128 KiB 94.81% to 92.28% (740 to 492
  drops; 444 to 4 unreduced), CUBIC there 99.04 to 98.71 (674 to 459; 397 to 12), NewReno 100 Mbit/s, 20 ms, 1 ms,
  128 KiB 92.93 to 91.22 (992 to 842; 842 to 487), CUBIC there 96.44 to 95.69 (1,476 to 1,140; 1,176 to 487),
  NewReno 100 Mbit/s, 10 ms, 1 ms, 64 KiB 89.89 to 89.40 (449 to 374; 370 to 240). One row gains 2 drops.
- Also taking a short loss in the taught period as congestion: 12 rows lose over 0.1 point (NewReno 1 Gbit/s, 20 ms,
  1 ms, 512 KiB 92.59% to 86.56%, 85.77 without the cap cut). Rejected.
- An oracle (each 1 Gbit/s polled row's drops at most the 50 us host's on its path) fails on HEAD (750 us) and passes
  with the rule; it lands with the rule.

## Found

On HEAD a coarse host's slow start grows on while each turn's losses count as probes: the grid's NewReno row at 1 Gbit/s,
20 ms each way, 1 ms turns and 512 KiB holds 36.3 MB at its first 98 losses and 39.9 MB still in slow start (a 5 MB
path); the executor's 1 ms rows lose 128 with no reduction. A dated Remaining.

## Next

1. The operator's call on the drain rule's trade, or a rule that keeps the five rows' share (a loss the path's rate
   caused, told from a train's depth by the round's delivery rate against the turn's trains).
2. The coarse host's slow start that grows on through probe losses (above).
3. Carried: Prague on a jittered 1 ms host; NewReno's and CUBIC's 105.3 MB/s on the fixed 774 KB window; the lossless
   gap and its window cuts; the slow-start window under a pacing-limited flight; the dry reading, two-trains, drain trace.
