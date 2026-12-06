# 2026-12-06: NET-PATH, a 60 Hz host's ceiling with the lesson pinned, and S's latch off whole-turn paths

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[ask-default note](2026-12-06-net-path-ask-default-holders.md)'s Next 2, the
[60 Hz note](2026-12-06-net-path-coarse-stands-whole-turns.md)'s Next 3). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix:
47639041061 has 32 jobs passed (its required-result job queued); 47668094613 and 47651431097 wait in preflight;
47690049801 (e9cc0a47d, the first run with `kAsksByDefault`) is pending.

**Offline, from the held 60 Hz traces.** HEAD's exact row sends its first 259,072-byte train (the link drains 208,333
a turn) at 1.754 s and holds its queue within 3 KB of the 512 KiB buffer by 1.921 s, ten turns later; its first drain
is published at 2.438 s and its first lesson at 2.671 s. The queue is empty at the start of the 1.787, 1.804 and 1.821 s
instants (each peak a train less one datagram), so the link is busy without a break for six gaps before 1.921 s, less
the ACK's return: eight counted gaps (133 ms) cannot publish in time whatever the licence (corrected after the run;
first written as ten turns).

## Rule, bounds and predictions (committed before the run)

Binary: `build/track-c-span-reading-trace.diff` (applies to HEAD unchanged). HEAD must first reproduce 114 and 138
drops on the 60 Hz exact and jittered rows (`CRD_ROW_SPEC` 16666667,12500000,1048576,1000000,{0,0 | 1,5},0).
- Run 1, the ceiling a lesson before the first loss could reach: `CRD_PIN_CAP` at the link's 208,333 bytes a turn in
  whole datagrams, rounded down (207,552), on both rows under HEAD and under H. Bounds from HEAD: at most 114 and 138
  drops, rate at 98% of HEAD's 11.97 and 11.92 MB/s or more; the 50 us host's 70 the target. If pinned HEAD meets
  them, the lesson's timing is the 60 Hz lever; if not, it is not, and a sooner lesson is the wrong arm. If pinned H
  equals pinned HEAD (drops and rate within 1%), H's 177 and 220 are the cap's overshoot arriving sooner, and the
  half-step fall against the steady credit needs no arm of its own; otherwise it is H's own defect.
- Run 2, S's latch: a jittered (5%) 1 ms host on a 1.5 ms path, fits and 1 MiB windows, under HEAD, S, H and S x H,
  with the exact 1.5 ms rows and the 50 us host as controls (`CRD_ROUNDS` for every lesson). A 1.5 ms path puts both
  ends' waits half a turn from any turn edge, so heads stand only on a queue. If HEAD reads no lesson under the
  link's 123,648 bytes and holds 98% of the exact row's rate there, the licence should follow how the path's delay
  sits against the turns, not the latch's jitter alone.

Predictions: pinned HEAD and pinned H both at 0 drops, rates 11.9 or more (the host never offers more than the link a
turn); run 2's HEAD at the exact row's rate with no lesson under 123,648, S equal to HEAD or worse.

## Results (`build/track-c-span-reading-trace.diff`, outputs in the lane's `scratch/q13`)

HEAD reproduced 114 and 138 drops (11.97, 11.92 MB/s); H 177 and 220. **Run 1, pinned at 207,552:** HEAD 0 and 0
drops at 11.93 and 11.98 MB/s; H 0 and 0 at 11.94 and 11.84. A lesson at the link before the first loss takes both 60 Hz rows past
the 50 us host's 70 drops, so its timing is the 60 Hz lever, and H's extra drops are the cap's overshoot arriving
sooner. By the rule, H's jittered row is a miss: 1.12% under pinned HEAD's rate (99.3% of HEAD's own), so H keeps a
rate cost at 60 Hz jittered with trains held at the link, not closed.
**Run 2, 1.5 ms path (MB/s, drops, first lesson):** fits: HEAD exact 114.9/0 (107,456), jittered 106.7/0 (107,456);
S 120.3/0 (none); H 119.6/0 (125,120); S x H 120.1/0 (none); 50 us host 119.9/8. 1 MiB: HEAD exact 115.8/12 (123,648
then 114,816), jittered 111.0/39 (125,120); S 119.8/39; H 119.2/0 (126,592); S x H 120.1/10; 50 us host 119.9/175.
Prediction missed. HEAD reads 107,456 on the exact host as on the jittered one (trains of 259,072 at that lesson):
the fits under-read is read inside the step trap and vanishes under H, as on the 1 ms fits rows, so HEAD's rows
confound cause (2) and cannot test it. Under H it is open: the jittered host holds 119.6 and 119.2 MB/s on the
1.5 ms path, against H's 90.4 and 92.0 on the jittered 2 ms rows (the cross) but 118.8 and 118.2 on 1 ms; a 2.5 ms
row discriminates. HEAD's exact 1 ms host on this path is 4.2% under
the 50 us host (114.9 against 119.9), a loss on a path the phase oracle had not covered.

## Step 2 (rule and prediction, committed before its run)

H on the exact 1.5 ms fits and 1 MiB rows. H closes that loss if both reach 98% of the 50 us host (117.5 and 117.5
MB/s) with a first lesson at 123,648 or more and drops at most HEAD's 0 and 12. Prediction: met.

## Result, step 2

H exact 1.5 ms: fits 119.7 MB/s, 0 drops (first lesson 125,120); 1 MiB 119.8, 0 (123,648). Prediction met: H closes
the 1.5 ms loss on both hosts. H's remaining 60 Hz drops are the overshoot a timely lesson removes (run 1).
Tree restored; release rebuilt from HEAD (the executor case passes, 3,521,320 assertions); MSVC win-debug builds
`crd-net-tests` at HEAD (`kAsksByDefault`).

## Next

1. CI: this push's run (it supersedes 47690049801, the only run of `kAsksByDefault`: win-tidy and MSVC on it;
   MSVC win-debug built it here), 47639041061's required-result job, 47668094613's macOS lane (the kqueue
   set's first run), 47651431097.
2. Regression, rule first: a drain lesson published before a 60 Hz host's first loss (eight counted gaps take 133 ms
   and stands come only past a turn of queue: a span rule derived from the turn, judged first on the jittered 1 ms fits
   and 1 MiB rows, then 60 Hz against pinned 0 drops); with it, H under S x H's gates plus the 1.5 ms rows; H's
   1.12% rate cost on the pinned 60 Hz jittered row; cause (2) under H on a 2.5 ms jittered row. Carried:
   the served 500 us premise, jittered 1 ms 1 MiB's late first lesson and S x H's unrun gates.
3. Rotation (next slot): the startup chain, then the coarse host's fair share on a shared bottleneck; ACK_FREQUENCY's
   default items as the ask-default note's Next 4.
