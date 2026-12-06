# 2026-12-06: NET-PATH, is the coarse host's runaway-window rate real? A shared-bottleneck oracle before any rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[runaway note](2026-12-06-net-path-window-runaway-750.md)'s Next 3). User decisions on record: "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" (2026-11-01); "approve the downloads we need to do everything
properly, I will contect a lawyer later! DO NOT BLOCK ANYTHING CONTACTING A LAWYER IS ... HARD! I WANT NETWORK PART TO
BE COMPLETE AND PROPERLY DONE AND GOLD STANDARD AND ELITE" (2026-11-01). WSL2 linux-gcc-release; no cloud machine.
**CI:** nothing to fix: 47639041061 has 4 jobs running, none failed; 47668094613 and 47651431097 are still queued in
preflight; 47681583044 is pending.

**Why an oracle first.** Arm G (the window grows only while a flight reached half of it) lands the coarse hosts'
rates near the exact-timer host's (1 ms host at 1 Gbit/s, 10 ms one way, 256 KiB: 66.3% against 65.0; NewReno 500 us
rows at 20 ms one way: 59.6 and 57.6 against 51.9 and 50.8) where HEAD reads 85 to 94%, with fewer drops. Whether
HEAD's rate is a real gain (the train cap, taught by losses, is a burst control that serves the path better than
NewReno's halving) or the runaway (a window no loss reduces, which takes more than its share from a competing flow) is
not measured. A second variant of G on the same rows would not answer it.

## Rule, gates and prediction (fixed before any run)

- **S (share oracle).** Two flows of one controller through one 1 Gbit/s, 256 KiB drop-tail link for 10 s, one way 10
  and 20 ms: the first on a 500, 750 or 1,000 us host (HEAD, then arm G), the other an exact-timer host; controls two
  exact hosts and two hosts of the same turn half a turn apart; NewReno and CUBIC. Read the first flow's share and the
  link's use, in thousandths. Classing rule: a HEAD row whose coarse flow takes more than 550 (the even band of the
  1 ms share case) beside the exact host is the runaway, and HEAD's solo rate on that path is not a bound any arm must
  keep; a row at or under 550 leaves HEAD's solo rate standing, and G's loss of it there is a regression.
- **P (peaks, unwrapped).** The runaway note's table (1 Gbit/s, one way 10 and 20 ms, 256 and 512 KiB, turns exact,
  50, 250, 500, 750 and 1,000 us, both controllers), HEAD and G, printed one line a flow: rate, drops, cuts, end and
  peak window.
- **T (trace).** Per round on NewReno 500 us, 20 ms one way, 256 KiB, HEAD and G: window, the round's largest flight,
  which hold acted (window, pacer), cuts and drops.
- **Prediction.** S: HEAD's coarse flows take 550 or more beside the exact host on the 20 ms rows (a window no loss
  reduces does not yield), G's take 450 to 550; the controls stay in 450 to 550. P: HEAD's 250 us rows peak over
  1 GB, G leaves them unchanged (outside `drained_turn()`). T: under G every cut binds the next round's flight (the
  window held a send within two rounds of each cut), under HEAD none does.

## Results (one binary, `build/track-c-runaway-oracle.diff`; arm G behind `CRD_ARM=G`)

- **S refutes the runaway as unfairness (prediction missed); G is refuted.** Beside an exact-timer host HEAD's coarse
  flows take 212 to 355 thousandths (500, 750 and 1,000 us; both controllers; 10 and 20 ms one way), G's 135 to 300.
  The exact competitor's own use is within about 3% under both on 11 of 12 rows (NewReno 10 ms 500 us: 548 and 554
  of 1,000; the exception CUBIC 10 ms 750 us, 679 against 732), so HEAD's rate comes from link the competitor leaves.
  By the rule HEAD's solo rates stand (but see L below). Controls: two exact hosts 494 to 511; same-turn pairs 466 to
  500 except the 1 ms pairs at 10 ms (HEAD 594 and 556, G 568: outside the predicted band, carried); G cuts the pairs'
  use (NewReno 20 ms 1,000 us 867 to 599, 750 us 761 to 630).
- **T met for G, missed for HEAD.** NewReno 500 us, 20 ms, 256 KiB: HEAD's first two cuts (34.2 to 17.3 MB, then
  8.6 MB) leave the 5.3 MB flight unbound and the third (4.3 MB) binds; under G the first (5.52 MB) meets the flight and
  the second (2.77 MB) halves it, which a datagram a 40 ms round takes about 85 s to regain: 84.43% to 57.59% (exact
  host 50.80%).
- **P, peaks unwrapped.** HEAD peaks: 750 us 0.51 to 1.17 GB, 1,000 us 16.9 MB to 1.16 GB, 250 us 101 to 202 MB, 500 us
  22.5 to 40.2 MB, exact and 50 us 5.4 to 10.7 MB. G: 500 us 6.3 to 11.5 MB, 750 us 7.6 to 15.3, 1,000 us 6.0 to
  11.0; 250 us unchanged (met; their peaks, 101 to 202 MB, missed the predicted 1 GB). G's largest losses: 500 us
  rows (NewReno 20 ms 84.43 to 57.59 and 94.16 to 59.61), the 750 us 20 ms 256 KiB pair (86.07 to 76.74 and 83.38) and
  NewReno 1,000 us 10 ms 256 KiB (87.95 to 66.30); gains: 500 us 10 ms 256 KiB (NewReno 67.24 to 71.47, CUBIC 88.91
  to 95.56), CUBIC 500 us 20 ms 512 KiB (86.95 to 88.77). Drops fall on all twelve rows whose rate moves.
- **L (added after the results, rule before its run).** On the traced row both arms end window-bound after the first
  slow start (HEAD at 4.32 MB, G at 2.77 MB), and NewReno's climb back takes about 33 and 85 s, so a 10 s run reads
  where the halvings land. Rerun at 120 s the rows G moved most (NewReno 500 us 20 ms 256 and 512 KiB, NewReno and
  CUBIC 750 us 20 ms 256 KiB, NewReno 1,000 us 10 ms 256 KiB), HEAD, G and the exact host on each path. Rule: a row
  where G reads at least 98% of HEAD at 120 s lost only the first climb's timing; under 98% G loses steady rate.
  Prediction: G stays under 98% of HEAD on the NewReno 500 us rows; every HEAD row stays above the exact host's.
- **L's result (120 s; percent of the link, HEAD, G, exact host).** NewReno 500 us 20 ms 256 KiB 81.54, 74.04 (90.8%),
  73.23; 512 KiB 82.51, 77.42 (93.8%), 76.54; NewReno 750 us 20 ms 79.86, 77.98 (97.6%), 73.23; CUBIC 750 us 20 ms
  90.13, 89.70 (99.5%), 88.89; NewReno 1 ms 10 ms 79.24, 79.23, 81.25. G loses steady rate on three NewReno rows
  (prediction met) and keeps the exact host's on all five; HEAD's 1 ms row is under the exact host at 120 s (prediction
  missed), so the whole-turn case's 85% on that row (10 s) reads its first climb, not its steady rate. G's drops are at
  or under HEAD's on every row. A first scratch run's 32-bit denominator overflowed; the numbers are the rerun's.
- The 64 KiB 500 us executor case was not traced (G refuted). Tree restored; release tree rebuilt from HEAD; the
  executor case passes.

## Next

1. CI: 47639041061's last 4 jobs, 47668094613's macOS lane, 47651431097, 47681583044, and this push's run.
2. Regression (first priority): the fits-trap note's Next 3 (M's spans joined to the link on an L-with-eighths trace,
   DS's fits under-read inside the trap, an eighth-step rule at 60 Hz's HEAD drops, L's licence latched to irregular
   hosts with exact 1 ms 1 MiB at 120.5/128); carried: L's second executor-case failure, unserved 500 us, the grid,
   the drain note's Next 3 and the arm H note's Next 2 and 3.
3. Rotation next (the other item's slot): ACK_FREQUENCY on by default with its four connection tests; then the coarse
   host's fair share on a shared bottleneck, from S (212 to 355 beside an exact host). The runaway note's Next 5 stays
   carried.
4. Startup chain, the rotation after: the runaway's harm, measured before any rule: a 750 us host that turns exact
   mid-flow (and one whose credit opens), its burst and drops after the switch against an exact host's; a growth
   bound only with a cut response that keeps HEAD's 120 s rates and S's shares; the whole-turn case's 85% (10 s) read
   against the 120 s exact host. Carried: the 64 KiB 500 us case, 250 us hosts, the 1 ms same-turn pairs' 556 to 594
   split.
