# 2026-12-06: NET-PATH, the executor's fits check held to the phases' harmonic mean

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two (the
[repair row note](2026-12-06-net-path-repair-row-geometry.md)'s Next 2, first item). User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug at
935ed69f plus scratch knobs (delay, window, prints), all removed; LLVM 22 tidy clean; no cloud machine or engine change.
**CI:** nothing to fix. 47570884197 has no failed job (15 running); 47572037500 and 47574582436 were cancelled.

**Rule, fixed from the mechanism and HEAD before any arm is read.** An exact host is pinned to one phase of its
arrivals against its turns; a 5% jittered turn moves an arrival up to 50 us against the turn that serves it. The
reference is the exact hosts at one-way delays d-50 to d+50 us (trapezoid of five, 25 us apart), each with the window
its path holds where the row's window fits (`kHoldsAt`), else the row's 1 MiB. A credit-bound transfer moves its window
once a loop and the jitter averages the loop, so the reference is the harmonic mean of the five rates; the jittered
host meets 90% of it, and version 10's jittered run must not. The `drops <=` and `reductions <=` checks stay.

**HEAD, release and debug identical (3,091,264 assertions), MB/s.** Fits row: phases 120.36, 120.21, 105.33, 99.59,
99.63, harmonic 108.03, bound 97.22, jittered 100.56 (margin 3.4%; the old bound 94.79); version 10 62.41 fails.
1 MiB rows: harmonic 120.12, bound 108.11, jittered 118.82. Case time 2.3 to 3.1 s release, 16.6 s debug.

**Sweep (scratch knob moving the row's delay, its window at the path's hold), CUBIC, one-way ms: exact, bound,
jittered, old bound (90% of exact).** 0.94: 120.19, 108.10, 120.07, 108.17. 0.95: 120.36, 106.40, 120.07, 108.32.
0.96: 120.19, 105.34, 119.86, 108.17. **0.97: 120.24, 105.47, 103.43 (fails), 108.22 (fails).** 0.98: 120.08, 100.24,
100.73, 108.07 (fails). 0.99: 119.74, 100.11, 101.90, 107.76 (fails). 1.00: 105.33, 97.22, 100.56, 94.79. 1.01:
99.10, 95.54, 96.02, 89.19. 1.02: 99.58, 95.75, 97.52, 89.62.
The 0.5, 1.45, 1.5 and 1.55 ms holds pass (jittered 119.6 to 120.3, bounds 94.3 to 107.8), as does every 1 MiB row.
The reference's cliff is gone (0.98 and 0.99 pass) and the bound is stricter than the old one from 1.00 to 1.02 ms,
but its margin is thin beside the row (0.5% at 0.98 and 1.01 ms against 3.4% at 1.00), so an arm that changes the
packets' fill needs the padding control before a red here reads as an engine effect. 0.97 fails under both rules:
the jittered host falls about 30 us before the phase model says (its exact neighbours read 120 up to 0.99 ms), an
open cause that leaves the model unproven. At 0.95 ms with the path's own hold (761,728 bytes) the jittered row drops
nothing; the 68 drops were the 1 ms window, 12.5 KB past that path's hold.

## Next

1. CI: 47570884197's last jobs (30f4f2a0 and fa462250; the asking bound has no margin), then 47576665790 (2971d279).
2. Rotation (due next, the other item): the loss response on a single-datagram-loss link; then ACK_FREQUENCY's
   items, BBR (one in three), the Windows and macOS waits, the coarse share.
3. Bulk gap (the pair after it): the jittered host's onset at 0.97 ms (its measured shortest turn against the
   loop); SCReAM's low mode (the event the blind run's 52 KB skips); why the repair row lowers nothing from 108 KiB;
   the 0.95 ms jittered fits row's 68 drops. Then the written-ACK arm against the fixed bounds, with fuzz, debug,
   public-checks, tidy, the split link and loopback boards; the flag deleted; a lost-report case only the ride
   repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
