# 2026-12-06: NET-PATH, a loss sent before a drain lesson cuts the train cap no lower than the lesson

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 17's live regression (the
[span-reading note](2026-12-06-net-path-sixty-hz-span-reading.md)'s Next 2, first). User decision (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine.
**CI:** no red from this track: 47668094613 and 47651431097 hold only the macOS red 1a370d031 fixed; 47639041061 waits
on its required-result job; 47696320507 (version 17's complete run) is queued.

## Cause (version 17's `scratch/e1` traces, jittered 60 Hz served row)

The first reading (2.740 s) and the drain lesson (2.957 s, cap 259,072 to 204,608) land before the first loss is
declared (2.992 s). The lost packet left before the lesson, 198,720 bytes into a 259,072-byte train, so
`teach_train` cuts the cap to 198,720; the ceiling never doubles it back (inferred, untraced: a post-lesson train's
loss past 198,720 reads as a probe's, which clears the ceiling and doubles the hold), and the cap regrows a datagram at a time to 204,608 only at 4.159 s. Version 16's lesson came after
the loss (cut to 232,576, lesson 204,608 at 3.059 s). The served 500 us control shows the same cut (lesson 64,768 at
1.028 s, a pre-lesson loss to 61,824), there undone by the ceiling a round later.

## Rule, gates and predictions (committed before the run)

Arm F (congestion version 18): a non-probe loss of a packet sent before the drain lesson cuts the cap to the bytes
before it but no lower than the lesson's cap: the lesson already answers the queue the earlier, longer trains filled
(the reduction that follows answers its standing part), and a train the link drains a turn keeps that queue level.
A probe's loss, a drain probe's judgment and every loss of a packet sent after the lesson are unchanged.
- Rows (one binary, `CRD_ROW_SPEC` hook only, no trace): the three 60 Hz rows and the 50 us host on that path; the
  controls jittered 1 ms fits and 1 MiB, exact 1 ms 1 MiB, the 750 us served and unserved rows, 500 us served and
  unserved; against version 17's held figures (e1, reproduced by the landed build).
- Gates fixed from HEAD before the run: jittered 60 Hz rate 11.92 MB/s or more with at most 99 drops (the operator's
  gate); exact unserved and served 60 Hz at least 11.95 and 11.96 with at most 8 drops each; every control row
  byte-identical, or, where a pre-lesson loss follows a lesson (500 us served), drops at most and rate at least
  HEAD's; `[congestion]`, the executor case and the grid (`[.grid]`) pass, grid rows identical or better in both.
- Predictions: jittered 60 Hz 11.92 or more with 99 drops (the episode's drops come before the lesson); exact 60 Hz
  rows and the 1 ms and 750 us controls byte-identical; served 500 us at most 164 drops.

## Arm F result (`CRD_ROW_SPEC` with a version field; one binary, versions 17 and 18)

F misses: jittered 60 Hz 11.78 (99), 2,006 bytes a second under version 17; served 500 us 120.455 (150) against
120.471 (164); every other row and the grid's 400 rows identical, `[congestion]` and the executor case pass. Traced
(`T` per train loss, `L` per lesson): F holds the pre-lesson losses at 204,608, but a packet sent at the lesson's own
instant, 198,720 bytes into its train and before the reduction (2.992 s), is lost at 3.025 s and cuts to 198,720 as
version 17's did. On the 500 us host the lesson is v16's one train (64,768) over a turn that drains 62,500: F's floor
there sat above the link's drain and delayed two real cuts (63,296 and 61,824).

## Arm G (committed before its run)

A non-probe loss of a packet sent before the first reduction after a drain lesson cuts the cap no lower than what the
link drained a turn at that lesson, in whole datagrams (TurnDrain's reading, not the lesson's cap): the queue the
lesson answers stands until that reduction drains it, and a train of the drain keeps it level. Same rows and gates.
Predictions: jittered 60 Hz keeps 204,608 from 2.957 s, rate 11.92 or more with 99 drops; served 500 us identical to
version 17 (its floor 61,824 lets both cuts through); every other row and the grid identical.

## Arm G result, and arm W (committed before W's run)

G meets every row gate: jittered 60 Hz 11.97 MB/s (99 drops), the other 53 executor transfers (each printed under
versions 17 and 18 in one binary) and the grid's 400 rows identical; the floored losses all left at or before the
lesson's instant. But a stale-floor probe fails it: a taught 750 us to 2 ms host whose 1 Gbit/s link halves or
quarters at 2 s (Flow, 1 ms path, 256 KiB) drops up to 61% more (CUBIC 750 us quartered 1,962 against 1,218) and
reduces up to twice more, because G's window stays open until a reduction that never came after the lesson.
Arm W: the floor covers a non-probe loss of a packet sent within one smoothed RTT of the lesson, the packets that
queued behind the queue it answers; later ones meet trains that keep that queue level, so their loss is new news.
Gates as before, plus the stale-floor probe identical to version 17 or better on drops, reductions and acked.
Predictions: every row as G; the stale probe identical to version 17.

## Arm W result, and arm W2 (committed before W2's run)

W keeps G's rows (jittered 60 Hz 11.97, 99; executor and grid otherwise identical) and clears the halved links, but
the quartered 750 us and 1 ms rows still drop more than version 17 (NewReno 1,129 and 1,719 against 1,063 and 1,435,
CUBIC 1,636 and 1,894 against 1,218 and 1,464, two of them with more reductions): a lesson recurring just before the
slowdown floors the losses of the round trip after it at a drain the link no longer has.
Arm W2: the floor covers only packets sent up to and including the lesson's instant (the trains the lesson judged and
the one its own turn sent behind the queue it read); every later loss is judged as version 17 judges it.
Predictions: jittered 60 Hz as G (its floored losses left at or before 2.957692952 s); the stale probe identical to
version 17 on every row, or else W2 is held.

## Arm W2 result, and arm P (committed before P's run)

W2 keeps G's rows but still misses the quartered 1 ms rows (NewReno 1,719 against 1,435, CUBIC 1,894 against 1,464,
CUBIC 750 us 1,448 against 1,218): a floor read before the link slowed is stale whatever its window. Held with F, G
and W. The trace names a second cause on the 60 Hz row: version 17's packet sent at 2.957692952 s, 198,720 bytes in,
is lost after the cut to 198,720 and judged against the length proven after the cut (198,720), so it reads as a
probe's loss: the ceiling (204,608) is cleared and the hold doubled, and the cap regrows a datagram at a time.
Arm P: a loss is judged by the length proven when its packet left, after a loss's cut as already after a drain
lesson (the proven length before the last non-probe cut, for a packet that left before it). No floor: every cut
stands, and the ceiling brings the cap back once a round proves the cut length. Gates as before; the grid and the
stale probe each row at or above version 17 on acked and at or under it on drops and reductions.
Predictions: jittered 60 Hz cut to 198,720 at 3.009 s, back to 204,608 within two rounds, 11.92 or more with 99
drops; the other executor rows identical; any grid row that moves gains.

## Arm P result, and arm P2 (committed before P2's run)

P lifts the jittered 60 Hz row to 11.98 (99) but moves 94 of the grid's 400 rows both ways (G1 100 Mbit/s 20 ms
1 ms 128 KiB 830 to 1,476 drops), five executor transfers (one check fails) and 22 `[congestion]` checks: held.
Arm P2: only the drain lesson's own rule moves. A packet sent at or before the lesson's instant (version 17: before
it) is judged by the length proven before the lesson: the one its own turn sent left behind the queue the lesson
read, as the trains before it did. Gates as before (executor, grid and stale probe at or above version 17 on each
row). Predictions: jittered 60 Hz cut to 198,720 at 3.009 s and back to 204,608 by the ceiling within two clean
rounds, 11.92 or more with 99 drops; any other row that moves (a loss of a packet its lesson's turn sent) no worse.

## Arm P2 result, and the stale probe's own resolution (rule committed before its run)

P2 keeps every executor transfer but the jittered 60 Hz one (11.98, 99) and the grid's 400 rows identical, and
`[congestion]` passes; it misses its stale-probe gate on three quartered 1 ms-path rows (NewReno 1 ms 1,718 drops
against 1,435; CUBIC 1 ms 1,476 against 1,464; CUBIC 2 ms 12 reductions against 9), gaining on the other three.
Rule: run version 17 alone on the six quartered 1 ms-path rows with the link cut at 2 s and at 2 s plus one turn,
5 ms and 17 ms; per row, its swing is the largest minus the smallest drops, reductions and acked over those four. If
P2's delta at 2 s lies within version 17's swing on every row and measure, the probe cannot resolve one changed
judgment and the miss does not block P2 (recorded, with a rate step-down case added to the row's Remaining);
otherwise version 18 is held and version 17 stays.

Result: version 17's own swing over the four cut instants is 162 drops and 1 reduction on NewReno 1 ms, 2 reductions
on CUBIC 2 ms; P2's +283 drops and +3 reductions lie outside it. P2 is held, version 17 stays.

## Arm P3 (committed before its run)

P2 judged the lesson's own turn by the length proven before the lesson (259,072), though that turn's trains left
under the cap the lesson taught. P3 judges such a packet (sent at the lesson's instant) by the length the lesson
taught (204,608), whatever a cut since took; a packet sent before the lesson is judged as in version 17. On the 60 Hz
row the lost packet, 198,720 bytes in, is under both, so the prediction is P2's: 11.98 with 99 drops. Gates and the
stale probe's swing rule as for P2, read against the same version 17 swings.

P3 result: as P2 to the byte on every row (11.98, 99; executor and grid otherwise identical; the same stale-probe
misses), so held. The misses share one cause: a cut whose ceiling is kept doubles the cap back to a length proven
before the link slowed, where version 17's misjudged probe cleared it.

## Arm P4 (committed before its run)

P3 plus, from version 18, the ceiling's return bounded by what the link drains a turn while a queue stands
(turn_drain; unbounded with no reading): a length proven before the link slowed is no longer the path's. On the 60 Hz
row the drain is the ceiling (204,608), so the prediction stays 11.98 with 99 drops; the stale-probe rows at or
inside version 17's swing; gates and swing rule as for P2.

P4 result: identical to P3 on every row, held. Traced (NewReno 1 ms, quartered at 2 s): the lesson at 2.012 s is
version 16's one train (64,800) over a turn that now drains 31,250; its turn's packets lost 31,200 to 36,000 bytes in
are judged against 64,800, so not probes, the ceiling stays 64,800 and the cap's return outruns the slowed link.

## Arm P5 (committed before its run)

P3 with the lesson's turn judged by what the lesson read the link to drain, in whole datagrams (TurnDrain's reading,
at most the cap it taught), not by a one-train cap set above it; P4's ceiling bound dropped. Prediction: the 60 Hz row
as P3 (its reading is its cap, 204,608); the stale probe's lesson turns judged as version 17 judges them, so its rows
identical to version 17's or inside their swing. Gates and swing rule as for P2.
