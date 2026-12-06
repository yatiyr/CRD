# 2026-12-06: NET-PATH, arm H costs nothing at a fixed cap; its misses are the drain lesson's datagram

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (the
[credit-step note](2026-12-06-net-path-credit-step-trap.md)'s Next 3: arm H's misses, a new oracle each). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no
cloud machine. **No engine code landed; version 13's regression is still live on main.** **CI:** nothing to fix:
47639041061 has 23 jobs passed and 9 running, none failed; 47651431097 and 47668094613 wait in preflight.

**Reproduced first.** One binary with arm H behind a switch gives the held note's numbers to the digit (HEAD: 2 ms fits
jittered 91.80, 1 ms fits jittered 118.93, exact 1 ms 1 MiB 120.54 with 128 drops, served jittered 500 us turn 484,197
and minimum RTT 952,823; H: 90.38, 118.80, 119.99 with 128, 480,810 and 963,000).

**Oracle 1, the cap pinned at 125,000 (the link's turn).** HEAD against H: 2 ms fits jittered 120.23 and 120.23, 1 ms
fits jittered 120.14 and 120.14, exact 1 ms 1 MiB 119.96 and 120.01, 3 ms fits jittered 95.0 and 116.7, 0 drops each.
At a fixed cap H costs nothing on any missed row, so its misses come from the cap's own reading.

**Oracle 2, credit and ACKs.** The sender's turn ends are the pacer's on every row (2 ms: 426 of 435 and 428 of 437),
3 and 3 with nothing sendable; second-half ACK frames 11,621 and 11,631, server datagrams 182 and 185. Not credit and
not ACK load.

**Oracle 3, the lessons (`longest > turn_drain()`, each `L` drain / longest train / cap).** 1 ms fits jittered:
identical in both arms (one, 107,456 / 126,592), so its 0.1% is not a lesson. 2 ms fits jittered: HEAD one (80,960),
H a second at 1.37 s, 95,680 / 97,152, a train one datagram (1,472 bytes) past a reading 23% under the link's
125,000 a turn (the regression's known under-read; 3 ms: 85,376). Exact 1 ms 1 MiB: HEAD three at 125,120 (trains
5,888 and 7,360 past it); H five, three of them reading 123,648 (against trains 1,472, 2,944 and 1,472 past). The
hypothesis tested: a train one datagram past the reading proves no outrun.

## Arm R (rule and prediction, committed before its run)

Rule: the lesson is taught only by a train more than one datagram past the drain read (`longest > turn_drain() +
datagram`), the reading's own resolution. Prediction: HEAD with R is identical to HEAD on the four rows and the served
500 us row (their lessons' trains are 5,888 bytes or more past). H with R: 2 ms fits jittered at least 91.80 (the
second lesson goes), exact 1 ms 1 MiB at least 120.54 with at most 128 drops (the 123,648 lessons go), 3 ms fits
jittered at least 82.1; 1 ms fits jittered stays 118.80 (a miss R does not touch, so H stays held). Gates for any
landing (a version 17 rule): every grid row R moves at 98% of HEAD's rate or more with no more drops, and
`[congestion],[net-path],[quic-connection]` pass on release.

## Arm R's result: refuted (held as `build/track-c-arm-r-trace.diff`, with the trace and H's switch)

- Rows (MB/s; HEAD, R, H, H with R): 2 ms fits jittered 91.80, 91.80, 90.38, 91.86 (met: H's second lesson goes);
  exact 1 ms 1 MiB 120.54, 120.54, 119.99, 119.99, 128 drops each (missed: a 123,648 reading stays, now against a train
  two datagrams past it); 1 ms fits jittered 118.93, 118.93, 118.80, 118.80 (as predicted); served jittered 500 us
  unchanged by R. 3 ms fits jittered 82.15, 84.19, 82.15, 84.19: HEAD itself taught a one-datagram lesson there
  (85,376 / 86,848), so the prediction of HEAD with R identical missed on that row.
- Grid: 20 rows move, every one with more drops (1 Gbit/s, 20 ms, 512 KiB, 1 ms NewReno: 92.6% and 0 drops to 74.3%
  and 188; 100 us 256 KiB: 437 to 538 drops, 1 to 36 reductions). Cases: the version 13 lesson case fails 17
  assertions, all in its version 12 and 13 runs, which the scratch R reached (cap 127,200 against 125,000 + 1,000,
  reductions 32 against version 12's 9); a version 17 rule would not touch them. The grid refutes R.
- Read after the run: `TurnDrain::bytes` is the mean of the last standing turns rounded down to whole datagrams. A
  1 Gbit/s link drains 84.92 datagrams of 1,472 bytes a 1 ms turn, so a mean anywhere from 123,648 to 125,119 reads
  84 (123,648), a cap under the link; HEAD's means passed 125,120. Rounding the mean up (85, 125,120) is the
  candidate; whether H's turns drained 125,000 there is read first from the bottleneck's departures (`Q` lines).
- Tree restored; track release tree rebuilt from HEAD; the executor case passes (3,521,320 assertions).

## Next

1. CI: 47639041061's last 9 jobs, then 47668094613's macOS lane (the kqueue set's first run) and 47651431097.
2. Regression (first priority), rule first: the bottleneck's departures per turn on H's exact 1 MiB row, then the
   drain's mean rounded up to whole datagrams (the version 13 case's 125 MSS reads the same either way); the 2 and
   3 ms rows' 23 to 32% under-read stays the carried span rate over a proven-busy span, and HEAD's own one-datagram
   lesson on the 3 ms row (85,376 / 86,848; 82.15 against 84.19 without it) is read with it. Then H's 1 ms fits
   jittered 0.1% (its lessons are identical: trace its cap growth rounds), the dark-path tie and the served 500 us turn premise (which turn and sample set each). H
   lands only with every gate met, those not yet run included: the 4 MiB never-fills board, the loopback and netem
   boards, libFuzzer with its invariant, the debug and clang lanes.
3. Carried from the runaway note's Next 3 to 5, every item: the window runaway (peaks unwrapped, a growth rule for
   every host the cap or pacer holds, 250 us included, judged by one rule fixed first, with the 500 us 40 ms rows' and
   the 64 KiB 500 us case's mechanism traced); ACK_FREQUENCY on by default with its four connection tests;
   the 2 ms and 3 ms 1 MiB rows' lesson, the 1 MiB 1 ms row's 130,000 to 140,000, the grid, the stamped 1 ms row,
   the trace's `A` events, the DS trace's short instants, the jittered 1 ms estimator, version 12's mislabel, the
   in-phase tie, the 60 Hz short cap, 750 us 119.33, the cap band's credit resonance, a standing-queue proof, the
   frame-host note's Next 3, the version 14 guard note's Next 2-4, the coarse share's host interleave, random-loss 1%
   and 0.01% rounds, BBR one in three.
