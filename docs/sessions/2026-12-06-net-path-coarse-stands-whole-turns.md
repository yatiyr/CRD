# 2026-12-06: NET-PATH, a 60 Hz host's stands come in whole turns

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[licence-step cross](2026-12-06-net-path-licence-step-cross.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed.**
**CI:** nothing to fix: 47639041061 has one job running, none failed; 47668094613 and 47651431097 wait in preflight;
47683141978 was cancelled; 3318004bf has no run of its own yet (47684747799, 9d735701a, is pending).

**Run.** The cross's binary (`build/track-c-span-reading-trace.diff`, unchanged) on the 60 Hz exact and 5% jittered
served rows (100 Mbit/s, 1 ms each way, 1 MiB, 512 KiB buffer = 41.9 ms) under HEAD, H and S x H with `CRD_TRACE`,
`CRD_ROUNDS` and `CRD_TURNS`. Every row reproduced the cross to the digit (114, 177, 177; 138, 220, 367 drops).
Traces: `build/{none,H,SH}-16666667,12500000,1048576,1000000,{0,0,1,5}.txt`.

**What the instants show.**
- A 60 Hz head over the base reads in whole turns: on the exact row 0 or 16.667 ms, never between; on the jittered
  row 0.6 to 3.1 ms (the jitter) or 16.8 to 20.0 ms. With 1 ms paths against a 16.7 ms turn, no wait crosses a turn
  without a queue, so a stand there is a queue of a turn or more, not a wait.
- The instants read the link at every busy turn whether a head stood or not (207,552 to 209,024 bytes against the
  link's 208,333 a turn), but a turn counts only with a stand at both ends of its gap, and a queue under a turn reads
  no stand; the eight counted turns accumulate across separate stands (H's first mean, at 2.288 s, joins 1.971 to
  2.004 s with 2.221 to 2.288 s), and on all six traces no drain is published before the first loss (HEAD's jittered
  first, 206,066, at 3.042 s after the loss at 2.992 s).
- H's exact row, as a sequence (the cause of its 177 drops is not isolated): its judged pace fell to half steps at
  1.937 s, the next update came 67 ms later, and the sender sat on zero stream credit three turns running (1.971 to
  2.004 s, trains of 20,500, 11,776 and 50,048 bytes); from 2.087 s credit came every turn and the 259,072-byte trains
  (208,333 drained) overflowed 134 ms earlier than HEAD's (2.254 against 2.388 s; 177 drops against 114). HEAD sat on
  zero credit at 1.937, 2.021 and 2.038 s too. Both lose to the cap doubling past the link with no lesson.
- S's jittered miss: after the loss heads stand 16.8 to 19.2 ms over the base, under S's 41.7 ms bar (the whole
  buffer), so no lesson comes and the cap stays above the link (two more reductions, 367 drops); HEAD's half-turn stand
  learns 204,608 there, at the link (the stand is true on this row, unlike the jittered 1 ms rows' 80,960).

**Causes.** (1) Measured: the stand test withholds correct readings on a coarse host (every busy turn reads the link;
only turns between two stands of a whole turn count), so the lesson comes after the loss. (2) Deduced, untested: a
wait crosses a turn only where the path's delay sits near a whole number of turns (the 1 ms host's 1 ms paths), so S's
latch would follow that, not the jitter alone; a jittered 1 ms host on a 1.5 ms path tests it. (3) H's 60 Hz drops
follow its first half-step fall and the steady credit after it; which one costs them is open.

Tree restored; release tree rebuilt from HEAD; the executor case passes (3,521,320 assertions).

## Next

1. CI: 47639041061's last job, 47668094613's macOS lane (the kqueue set's first run), 47651431097, this push's run.
2. Rotation (batch 11 took the startup chain): ACK_FREQUENCY on by default with its four connection tests,
   then the coarse host's fair share on a shared bottleneck.
3. Regression after it, rule and bounds first (60 Hz exact at most HEAD's 114 drops, the 50 us host's 70 the target;
   jittered 138): a drain read from busy turns between sub-turn stands on a coarse host; S's latch on a jittered 1 ms
   host over a 1.5 ms path; H's half-step fall against its steady credit at 60 Hz (the bulk flow's `E` lines).
   Every other carried item is the row's dated Remaining (2026-12-06).
