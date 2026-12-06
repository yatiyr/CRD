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
HEAD's lesson (107,456 at 1,070 ms) withheld, the untaught cap doubles from 129,536 to 259,072, the window demotes
to half steps at 1,068, 1,077 and 1,085 ms (HEAD: 1,068 and 1,077, then never), L's first lesson comes at 1,091 ms
and the window demotes every 8 ms to the end (3 half steps in 12 updates per 25 ms against HEAD's 25 eighths), even
with the cap back at 116,288 to 122,176. 60 Hz under L teaches nothing (HEAD: one lesson jittered, 204,608, four
exact, 207,552, from half-turn stands); the waits bound there is 41.7 ms of queue.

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

- Discriminator met: L with eighth steps reads jittered 1 ms fits 119.9, 0 drops, no demotion (L 104.8); jittered
  1 MiB keeps 48 drops and 2 reductions after a 186,944 first lesson. Control: HEAD with eighth steps 120.0 and 119.2.
  It also lifts jittered 2 ms to 120.1 and 120.1, 3 ms to 115.4 and 107.7, exact 1 and 2 ms fits and 2 ms 1 MiB to
  120.1, 120.4 and 120.4 with 0 drops; misses: exact 1 ms 1 MiB 114.5 (153 drops, 2 reductions; HEAD 120.5/128),
  60 Hz 12.02 and 12.00 with 326 and 320 drops and no lesson.
- Reading M missed (`build/track-c-span-reading.py`). At the publish feeding each lesson: jittered 1 MiB 120,627 to
  134,674 (HEAD's mean 141,535 to 181,485), 2 ms fits 85,120, 2 ms 1 MiB 107,808 and 106,516, 3 ms 124,978 and
  135,680; past 1,085 ms it scatters about 15% (1 MiB 107,657 to 141,714). The mean turn (976 to 1,026 us) does
  remove the instants' mean gap (1,113 to 1,749 us); exact rows' M equals HEAD's reading (both 1,000 us). Not
  measured: whether the counted spans were link-busy (no link join), and fits under L read inside the trap.
- Diagnostic missed: HEAD's licence with eighth steps keeps its lessons (3 on each 60 Hz row) but drops 326 and 320
  (first loss 234 and 230 against 114 and 138; 11.35 and 11.63). HEAD's first slow start there runs on half steps
  to 2.2 and 2.6 s, eighth steps from the first update. 1 ms 1 MiB exact 120.2 with 96 drops, jittered 119.2/0.
- Tree restored; release tree rebuilt from HEAD; the executor case passes.

## Next

1. CI: 47639041061's last 4 jobs, 47668094613's macOS lane (the kqueue set's first run), 47651431097, 47681583044.
2. Rotation next (owed after two regression batches): the startup chain's slot; ACK_FREQUENCY on by default after.
3. Regression, rule first: join M's counted spans to the link (`Q` lines) on an L-with-eighth-steps instants trace,
   and check whether DS's fits under-read was read inside the trap, before any new reading; a step rule keeping
   eighths through a stall with 60 Hz's first slow start at HEAD's drops; L's licence scoped to irregular hosts (a
   tested latch) with exact 1 ms 1 MiB at 120.5/128. Carried: L's unidentified second executor-case failure,
   unserved 500 us, the grid, the drain note's Next 3 and the arm H note's Next 2 and 3.
