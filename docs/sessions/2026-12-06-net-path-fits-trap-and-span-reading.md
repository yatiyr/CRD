# 2026-12-06: NET-PATH, arm L's fits miss and a span reading per host turn

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[arm L note](2026-12-06-net-path-lesson-past-waits.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix:
47639041061 has 4 jobs running and none failed; 47651431097 and 47668094613 wait in preflight; 47679077027 was
cancelled; 47680188456 (c6abe21ec) is pending and 7d8175279 has no run of its own.

**Read from arm L's kept rounds traces (offline).** Jittered 1 ms fits under L reads 104.8 because the receive
window falls into the step trap ([credit-step note](2026-12-06-net-path-credit-step-trap.md)) before any lesson: with
HEAD's lesson (107,456 at 1,070 ms) withheld, the untaught cap doubles from 129,536 to 259,072, the stream window
demotes to half steps at 1,068, 1,077 and 1,085 ms (HEAD: 1,068 and 1,077, then never), L's first lesson comes at
1,091 ms and the window keeps demoting every 8 ms to the end (3 half steps in 12 updates per 25 ms against HEAD's 25
eighth steps), even with the cap back at 116,288 to 122,176. 60 Hz under L teaches nothing: HEAD's one lesson
(204,608 jittered, 207,552 exact) came from a half-turn stand, and the waits bound there is 41.7 ms of queue.

## Rule and prediction (committed before the runs)

- Discriminator, L with eighth steps held at the maximum (held `CRD_D8`): jittered 1 ms fits at or above 118.9 with
  0 drops and no demotion after the first promotion (the trap is its miss); jittered 1 ms 1 MiB keeps a drop (its
  181,056 over-read is the reading's miss). Control: HEAD with `CRD_D8` on 1 ms fits, exact and jittered.
- Reading M, computed offline from instants traces of HEAD and L: at each drain publish, the counted instants' bytes
  over their gaps (each from the instant before it) times the mean of the host's last published eight held paced
  gaps. Predicted within 2% of 125,000 at every publish past 1,085 ms on the jittered 1 ms rows (per-instant mean:
  106,000 to 181,000), within 1% of HEAD's reading on the exact rows; on the 2 and 3 ms rows' slow-start lessons and
  the 2 ms 1 MiB second (117,760) within 2% unless the counted instants themselves are wrong (jitter fakes the
  stand at both ends), which this run then names.
- Added after the discriminator, before its run: HEAD's licence with eighth steps (`CRD_D8`, no arm) on 60 Hz exact
  and jittered and both 1 ms 1 MiB rows, the cells a licence scoped to irregular hosts leaves to HEAD's lessons.
  Predicted 60 Hz drops at most HEAD's 114 and 138 (its one lesson is what bounds them); the 1 MiB rows recorded.

## Results (one binary, `build/track-c-span-reading-trace.diff`; HEAD and L reproduce every row to the digit)

- Discriminator met: L with eighth steps reads jittered 1 ms fits 119.9 with 0 drops (L 104.8), so its miss is the
  trap; jittered 1 MiB keeps 48 drops and 2 reductions after a 186,944 first lesson, the reading's miss. Control:
  HEAD with eighth steps 1 ms fits 120.0, jittered 119.2. L with eighth steps also lifts the jittered 2 ms rows to
  120.1 and 120.1, 3 ms to 115.4 and 107.7, the exact 1 and 2 ms fits and 2 ms 1 MiB to 120.1, 120.4 and 120.4 with
  0 drops; it misses exact 1 ms 1 MiB (114.5, 153 drops, 2 reductions; HEAD 120.5/128) and 60 Hz (12.02 and 12.00
  with 326 and 320 drops, no lesson).
- Reading M missed on every jittered row: past 1,085 ms it reads 93,840 to 128,055 (1 ms fits), 107,657 to 141,714
  (1 ms 1 MiB) and 31,893 to 151,130 (2 and 3 ms), though the mean turn (976 to 1,026 us) corrects the instants'
  mean gap (1,113 to 1,749 us). The exact rows' M equals HEAD's reading (gap and turn both 1,000 us). So the counted
  instants are wrong: a stand at both ends of a gap does not prove the link was busy across it.
- Diagnostic missed: HEAD's licence with eighth steps keeps its lessons but 60 Hz still drops 326 and 320 (first
  loss 234 and 230 against 114 and 138, rate 11.35 and 11.63): HEAD's half steps throttle 60 Hz's first slow start,
  and eighth steps alone undo that. 1 ms 1 MiB exact 120.2 with 96 drops, jittered 119.2 with 0.
- Tree restored; release tree rebuilt from HEAD; the executor case passes.

## Next

1. CI: 47639041061's last 4 jobs, 47668094613's macOS lane (the kqueue set's first run), 47651431097, 47680188456.
2. Rotation next (owed after two regression batches): the startup chain's slot; the asking note's Next 2
   (ACK_FREQUENCY on by default) the rotation slot after.
3. Regression after it, rule first: a step rule that keeps eighth steps through a credit stall (H's or D8's lever)
   but holds 60 Hz's first slow start at HEAD's drops; L's licence scoped to irregular hosts (a tested latch), the
   exact 1 ms 1 MiB row at 120.5/128; a reading over a proven-busy span, not stands at both ends, for the jittered
   1 MiB over-read. The arm L note's Next 2 (60 Hz jittered now read here), the drain note's Next 3 and the arm H
   note's Next 2 and 3 stay carried.
