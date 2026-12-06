# 2026-12-06: NET-PATH, congestion version 18 judges a drain lesson's own turn by the drain it read

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 17's live regression (the
[span-reading note](2026-12-06-net-path-sixty-hz-span-reading.md)'s Next 2, first). User decision (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, MSVC win-debug; no cloud machine.
**CI:** no red from this track (47668094613 and 47651431097 hold only the macOS red 1a370d031 fixed; 47696320507 queued).
Each arm's rule and gates were committed before its run (git history of this file, from 7d533765f).

## Cause and arms (jittered 60 Hz served row; gate 11.92 MB/s, at most 99 drops)

Version 17's lesson (2.957 s, cap 259,072 to 204,608) came inside the loss episode. A loss sent before it cut the cap
to 198,720 (3.009 s); a packet of the lesson's own turn, 198,720 bytes in, was then judged against that cut, read as
a probe's loss (ceiling cleared, hold doubled), and the cap reached 204,608 again only at 4.159 s: 11.78 MB/s.
- F, floor at the lesson's cap for pre-lesson losses: 11.78, missed (the lesson-turn loss still cut).
- G, floor at the lesson's read until the next reduction: 11.97, all rows kept, but a taught host whose link halves or
  quarters later (Flow, 1 ms path) dropped up to 61% more on the stale floor; W (one RTT window) and W2 (lesson
  instant) still missed the quartered rows. Held.
- P, every loss judged by the length proven when it left: 11.98 but 94 grid rows, 5 executor transfers and 22
  `[congestion]` checks moved. Held.
- P2 and P3, the lesson's turn judged by the pre-lesson length or the lesson's cap: 11.98, all held rows identical,
  but outside version 17's own swing over the step's instant (rule committed first: steps at 2 s, +1 turn, +5, +17 ms;
  NewReno 1 ms quartered 1,718 drops against 1,435, swing 162). P4 (ceiling bounded by the drain) equal. Held: the
  lesson there was version 16's one train (64,800) over a turn that drains 31,250.
- **P5, landed as version 18**: the lesson's turn judged by the drain the lesson read (whole datagrams, at most its
  cap). Jittered 60 Hz 11.98 MB/s, 99 drops (version 16 11.92 with 138; version 17 11.78); traced: cut to 198,720
  at 3.009 s, the ceiling returns 204,608 at 3.092 s. The other 53 executor transfers (each printed under 17 and 18
  in one binary) and the grid's 400 rows byte-identical. Step probe: every shift-0 delta inside version 17's swing
  (NewReno 1 ms +2 drops, CUBIC 1 ms +12 of 171, NewReno and CUBIC 750 us fewer drops; NewReno 750 us 33,600 bytes
  less acked, a swing the step's own instant dominates, so acked tests nothing there).

## Evidence (version 18)

Linux release: all of crd-net-tests (1,324 cases, 8 skipped), the executor case and `[congestion]`; guards (19);
congestion, QUIC connection and recovery corpora replay; libFuzzer 200 s each on a u64 build (259,363, 9,061 and
267,653 runs) and 60 s each on the landed u32 build, nothing found. The read is kept as a u32 datagram count so CUBIC
stays under a third of `kCongestionSlotBytes` (a u64 failed that check, 2,256 against 2,240). MSVC win-debug builds
and passes `[congestion]` and the path-control cases. New checks: the executor case's jittered 60 Hz rate at or above
version 16's and drops at most version 17's (version 17 fails it, 11,784,131 against 11,924,876); the controller
case's 750 us to 4 ms turns identical to version 17.

## Next

1. CI: 47696320507 (version 17's complete run, the macOS fix's first hosted proof) and the run carrying version 18;
   win-tidy and MSVC on `kAsksByDefault`; 47639041061's required-result job; 47668094613, 47651431097. Fix red first.
2. The lesson's turn matched by turn, not by instant: `IoLoop::poll` reads the clock for its receives and again for
   `on_timers`' sends, so on a real host no send shares the lesson's instant and version 18 does not fire there
   (closed in the simulator only). Then a rate step-down case in the suite (this note's probe, in
   `build/track-c-pre-lesson-trace.diff`; at shifted step instants version 18 drops up to 57 more, NewReno 750 us
   1,058 against 1,001, inside the swing).
3. Carried from the span-reading note's Next 2 and 3 unchanged: H beside version 17/18, the jittered 60 Hz host's
   first slow start (99 against the 50 us host's 70), H's pinned 60 Hz cost and the 1.5 ms rows, cause (2) on a
   2.5 ms jittered row, the served 500 us premise, jittered 1 ms 1 MiB's late first lesson, S x H's unrun gates,
   version 17's owed 2/4/8 ms rows and Prague 60 Hz; rotation: the startup chain, the coarse host's fair share,
   ACK_FREQUENCY's default items.
