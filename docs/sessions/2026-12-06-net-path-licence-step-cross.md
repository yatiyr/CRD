# 2026-12-06: NET-PATH, the lesson's licence crossed with the receive window's step rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[fits-trap note](2026-12-06-net-path-fits-trap-and-span-reading.md)'s Next 3). User decision (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing
to fix: 47639041061 has 3 jobs running and none failed; 47668094613 and 47651431097 wait in preflight; 47681583044 was
cancelled and 47683141978 (4a22f1dda) is pending.

**Why a cross.** Two defects are known: the receive window's step trap (arm H, a rule) and the lesson's licence and
reading (arms S, latched DS, and L). Every arm so far was judged alone or beside D8, a diagnostic. One binary
(`build/track-c-span-reading-trace.diff`) runs {HEAD, S, L} x {HEAD's step, H}, with D8 as the control column.

## Rule, gates and prediction (fixed before the runs)

- Rows: the twelve traced rows (1, 2, 3 ms one way; fits and 1 MiB; exact and 5% jittered 1 ms turns), 60 Hz exact
  and jittered served, served 500 us exact and jittered, 750 us served and unserved; added: a 50 us host on the 1 ms
  fits and 1 MiB paths (the near-exact host the 1 MiB row's 120.54 against H's 119.99 is read against).
- Gates, the [arm L note](2026-12-06-net-path-lesson-past-waits.md)'s verbatim: jittered 2 ms fits, 2 ms 1 MiB,
  3 ms fits, 3 ms 1 MiB at 99.3, 105.1, 101.0, 89.6 MB/s with at most 67, 18, 0, 0 drops; jittered 1 ms fits and
  1 MiB at 118.9 and 117.3 with no drop; 750 us first slow start at or under HEAD's 186 served and 130 unserved;
  served 500 us 132 and 47; 60 Hz jittered 11.92 with at most 138 drops; every exact row at 98% of HEAD or more; the
  grid at 98% with no more drops; `[congestion]` and the executor case pass. A combination lands only with all met.
- Predictions. H on 60 Hz: identical first drops and at most HEAD's 114 and 138 drops, rate within 1% (its first slow
  start runs on half steps, which H leaves as HEAD's). S x H: jittered 1 ms fits at least 118.9 with 0 drops if DS's
  fits under-read was read inside the trap; the four 2 and 3 ms gates met (S met them alone); jittered 1 MiB missed
  (DS's first past-waits reading comes at 1,092 ms with 372,202 bytes queued). L x H: jittered 1 ms fits met (the
  trap was L's miss); jittered 1 MiB keeps drops (first lesson 181,056 to 186,944); 60 Hz jittered missed (no
  licence: the waits bound is 41.7 ms of queue). S and S x H on exact rows: HEAD's and H's (S is latched to irregular
  hosts): H's 120.2/0, 120.3/0, 120.3/0, 119.99/128, 3 ms identical. The 50 us host on 1 ms 1 MiB at or under 120.0:
  HEAD's 120.54 then reads past the near-exact host.

## Results (one binary; HEAD reproduces every held row to the digit; outputs `build/track-c-x1a.out`, `x1b.out`)

MB/s (drops), jittered rows 1 fits, 1 MiB, 2 fits, 2 MiB, 3 fits, 3 MiB, then 60 Hz exact and jittered:
- HEAD 118.9, 117.3, 91.8, 90.4, 82.1, 81.8; 11.97 (114), 11.92 (138). H 118.8, 118.2, 90.4, 92.0, 82.1, 81.8;
  11.94 (177), 11.93 (220). S 101.2, 118.8 (53), 98.2 (69), 99.6 (69), 113.4, 106.9; 11.97 (114), 11.21 (240).
- **S x H 119.6, 116.9 (64), 118.4, 120.4, 113.4, 106.9**; 11.94 (177), 11.65 (367). L x H 119.6, 116.5 (75),
  120.1, 119.4, 115.3, 107.6; 11.68 (240), 11.65 (367). D8 controls: S x D8 as S x H within 1% on the twelve
  traced rows (60 Hz 326, 320); L x D8 reproduces the fits-trap note.
- Exact rows: S x H equals H (1 ms fits 120.2/0, 2 ms fits 120.3/0, 2 ms 1 MiB 120.3/0, 1 ms 1 MiB 119.99/128, 3 ms
  identical), all at 98% of HEAD or more; L x H's 1 ms 1 MiB 117.8 with 165 drops (97.7%, missed). 750 us first
  slow starts 186 and 130 and served 500 us 132 and 150 identical to HEAD under S x H.
- 50 us host: 1 ms 1 MiB path 119.56 with 206 drops, 1 ms fits path 120.04 (6); added after the first phase was
  read, the 60 Hz path 11.97 (70).
  H's 119.99/128 on the 1 MiB row beats the near-exact host's rate and drops; HEAD's 120.54 reads past it.
- Executor case: S x H and H fail only the served 500 us premise (961,620 against 963,000, H's known miss); L fails
  line 783 for NewReno and CUBIC on the 1 MiB pair (L's "second" failure is the CUBIC copy, closed) and the 60 Hz
  rate check (11.21 against 11.25). L x H fails 783 twice and the premise.

**Predictions.** S x H met on fits (DS's fits under-read was the trap: 101.2 to 119.6), the four 2 and 3 ms gates and
the exact rows; missed, as predicted, on jittered 1 MiB (64 drops; first lesson 126,592 at 1,253 ms). **H on 60 Hz
missed**: 177 and 220 drops against 114 and 138 (rates within 0.3%); deduced, not traced: its held eighths open credit
in 60 Hz's first slow start, as D8's do more (326, 320). L x H missed as predicted. No combination meets every gate; none lands.

**What survives.** Licence S with step rule H. Measured misses: jittered 1 ms 1 MiB (a cap at the link's turn before
the 1,092 ms overflow); 60 Hz jittered twice over: S alone removes its one lesson (11.21, 240 drops, as L) and H's
eighths add drops (220; together 367; the 50 us host drops 70 there); the served 500 us premise. Not run under S x H:
the dark-path tie (H's other failure), `[congestion]`, the grid, unserved 500 us. L latched to irregular hosts is
closed by deduction: its jittered cells are L x H's (75 drops on 1 MiB, 367 at 60 Hz), its exact rows H's. Tree restored; release tree rebuilt from HEAD; the
executor case passes (3,521,320 assertions).

## Next

1. CI: 47639041061's last 3 jobs, 47668094613's macOS lane, 47651431097, 47683141978 and this push's run.
2. Regression, rule first, on S x H: 60 Hz jittered's lost lesson under S and its first slow start under H's
   eighths (credit and cap per round against the 50 us host's 70 drops), then jittered 1 ms 1 MiB's late first
   lesson, the served 500 us premise, and S x H's unrun gates (dark-path tie, `[congestion]`, grid, unserved
   500 us). Operator question: exact 1 ms 1 MiB, H 119.99/128, HEAD 120.54/128, 50 us host 119.56/206. Carried: M's link join, the grid and H's unrun gates (4 MiB board, loopback and netem boards, libFuzzer,
   debug and clang lanes), the drain note's Next 3 and the arm H note's Next 2 and 3.
3. Rotation after one more regression batch (one in three): ACK_FREQUENCY on by default with its four
   connection tests; then the coarse host's fair share on a shared bottleneck. Carried: the share-oracle note's
   Next 4 (runaway harm, the 64 KiB 500 us case, 250 us hosts, the 1 ms same-turn pairs' 556 to 594 split) and the
   window-runaway-750 note's Next 5.
