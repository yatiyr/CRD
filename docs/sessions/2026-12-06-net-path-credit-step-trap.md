# 2026-12-06: NET-PATH, the receive window's step demoted by the stall it causes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[turn-ends note](2026-12-06-net-path-turn-ends-credit-stalls.md)'s Next 2). User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to read: 47668094613 and
47667509389 are still queued, 47669633977 was cancelled.

**Read from the held turn-ends trace (3 ms fits, jittered, cap pinned at 125,000).** The receiver's stream updates
run a cycle of about 14 ms: three eighth steps about 2 ms apart, one eighth that takes 4 to 5 ms (past half a round
trip), so `QuicReceiveWindow` drops to half steps, the next update waits for half the window (637 KB), and the
sender, 871 KB in flight under the 1,274,240-byte window, runs out of stream credit; its stall is the next slow
eighth. 24 demotions against the 23 credit stalls; 871 KB plus an eighth fits the window, plus a half does not.
The 1 MiB rows demote 1 to 6 times.

## Rule and prediction (committed before the run)

- Baselines first (held trace, no arm): demotions after the first promotion on the exact 1, 2 and 3 ms rows and on
  the unpinned jittered rows. Exact rows stay byte-identical only if they never demote after promoting.
- Diagnostic D8 (held switch, eighth steps at the maximum whatever the pace), 3 ms fits jittered at 125,000:
  predicted no send gap of 3 ms or more after the first 50 ms (HEAD at the same pin: 23) and at least 101.0 MB/s
  with 0 drops (HEAD at the pin: 95.0). If stalls remain, the step is not the lever and no demotion rule is designed.
- Gates for any landed rule, fixed from HEAD before an arm is read: the 4 MiB never-fills board equal to HEAD; the
  64 KiB 50 ms `paced_peer` case; the asking row's `server_acks * 4 <= off`; version 13's kept rows; a deterministic
  model of this row (1,274,240 window, 125 MB/s, 3 ms each way, at most 125,000 a 1 ms turn) that reproduces HEAD's
  cycle and fails on HEAD. Without that model the arm is held.

## Baselines and D8 (held trace; MB/s, drops; gaps are sender send gaps of 3 ms or more after 50 ms)

- D8 at 125,000 met its prediction: 3 ms fits jittered 116.4, 0 drops, 0 gaps (HEAD at the pin 95.0, 23 gaps).
  D8 at 125,000 also lifts the 1 MiB 1 ms jittered row to 120.0 (gate 117.3); 2 ms rows 120.2, 3 ms 1 MiB 108.3.
- Exact rows demote on HEAD (1 ms fits 15, 2 ms fits 7, 1 ms 1 MiB 48, 2 ms 1 MiB 6; both 3 ms rows 0), so a rule
  that judges pace differently cannot keep them byte-identical. Restated before the arm: the 3 ms exact rows stay
  byte-identical; every other exact row keeps its HEAD rate within 0.5% and drops at most HEAD's (HEAD: 1 ms fits
  108.8/0, 2 ms fits 111.7/67, 1 ms 1 MiB 120.5/128, 2 ms 1 MiB 117.3/18).
- Unpinned jittered rows on HEAD: 1 ms fits 118.9 (2 demotions), 2 ms fits 91.8 (3), 3 ms fits 82.1 (0),
  1 ms 1 MiB 117.3 (45).

## Arm H (rule and prediction committed before the run)

Rule: at eighth steps the reader's pace is judged as at half steps, over half the window: a window at its maximum
told each eighth keeps that step until half of it has been read since the update that last judged the pace, and
drops to half steps only if that half took two round trips or more (the same doubling pace, W/4 a round trip, read
over four eighths instead of one). Half steps and windows under the maximum keep HEAD's rule exactly.
Predictions: a deterministic unit model of this row (python sketch: one 5 ms writer pause) holds HEAD in the cycle
(58 stalled turns after 200 ms, 104.1 of 125 bytes a microsecond) and the arm at 0 and 125.0; the in-tree model must
fail on HEAD. Traced rows: 3 ms fits jittered at 125,000 at most 1 gap, at least 101.0, 0 drops; unpinned 3 and 2 ms
jittered rows within 1% of HEAD (the cap holds them); 1 ms fits jittered at least 118.9 and 1 MiB 1 ms jittered at
least 117.3; exact rows as restated above; the 64 KiB `paced_peer` case, the 50 Mbit/s windows case and the whole
crd-net-tests pass unchanged.

## Arm H's result: held (three rows and two cases miss)

- Met: the in-tree model fails on HEAD exactly as the sketch (58 stalled turns, 104,093 bytes a millisecond after a
  5 or 10 ms pause; the arm 0 and at least 123,750), and so does the new fuzz seed `window-eighth-held-over-half`.
  3 ms fits jittered at 125,000: 116.7, 0 drops, 1 gap (HEAD 95.0, 23). Exact rows: both 3 ms identical; 1 ms fits
  120.2/0 (HEAD 108.8/0), 2 ms fits 120.3/0 (111.7/67), 2 ms 1 MiB 120.3/0 (117.3/18). Unpinned: 3 ms fits 82.1
  identical, 1 MiB 1 ms 118.2 (117.3).
- Missed: 2 ms fits jittered unpinned 90.4 against 91.8 (-1.55%, gate 1%; 0 gaps either way, demotions 3 to 1, so
  the loss is not credit); 1 ms fits jittered 118.80 against its kept 118.93 (version 13's row); exact 1 ms 1 MiB
  120.0/128 against 120.5/128 (-0.46%: inside the restated 0.5%, but that bound was set after D8's -0.29% there was
  read, with no mechanism behind it, and the rows are deterministic, so it counts as a loss).
- Two cases fail (both pass on HEAD): the dark-path case's `ties != 0` (HEAD's only tie is run 4, live 1 dark 1;
  under H no run ties), and the executor case's premise `2 * turn >= min_rtt` on the served, 5% jittered 500 us
  host: HEAD 968,394 against 952,823, H 961,620 against 963,000.
- The arm is held as `build/track-c-arm-h-held.diff` (rule, restated unit sub-case, model case, fuzz invariant and
  seed); the trace, with the spec's turn and minimum RTT and the tie print, as `build/track-c-step-trap-trace.diff`.
  Tree and track release tree rebuilt from HEAD; the executor case passes.

## Next

1. CI: 47668094613's macOS lane (the kqueue set's first run), then 47651431097; both still queued (47667509389's
   jobs were cancelled; only its required-result job lists as queued). Fix every red first.
2. Rotation slot next (one in three), owed to the startup chain (batch order: chain, then kqueue);
   ACK_FREQUENCY on by default the rotation after.
3. Arm H's misses, a new oracle each, rule first: why the 2 ms fits jittered row loses 1.55% with fewer demotions
   (its update count and the ACKs they draw against HEAD, the cap's turn ends), the exact 1 ms 1 MiB row's 0.46%,
   and what moves the served jittered 500 us host's minimum RTT 10 us and the dark-path tie. Land H only with every
   gate met, including those not yet run: the 4 MiB never-fills board (HEAD re-read), the loopback and netem
   boards, libFuzzer with the new invariant, and the debug and clang lanes.
4. Carried from the turn-ends note: the 2 ms rows' and 3 ms 1 MiB row's lesson (span rate over a proven-busy span),
   the 1 MiB 1 ms row's 130,000 to 140,000 (D8 at 125,000 read 120.0 there), the grid, the stamped 1 ms row, the
   trace's `A` events, the DS trace's three short instants against credit stalls; the DS note's Next 4-5 (BBR one
   in three).
