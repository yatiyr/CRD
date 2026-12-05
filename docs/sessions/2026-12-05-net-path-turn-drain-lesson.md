# 2026-12-05: NET-PATH, a coarse host's trains outrun the link before any loss, measured and held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch. User decision on record (2026-11-01):
"I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release here; no cloud machine.
**CI:** nothing to fix: 47493660669 has no failed job (11 still running); 47500277075 (bbf7b95e) was cancelled;
47500964775 (1f7aa274) is pending.

**Cause (new trace: each round's minimum RTT, window and cap, with the bottleneck queue).** The 750 us host (version
11, 1 Gbit/s, 50 us each way, 512 KiB queue) proves a 129,536-byte cap with no loss while the queue grows from 71 to
143 KB: a turn drains 93,750 bytes, and the proof reads only losses. The cap then doubles to 259,072, and that probe
overflows a 380 to 430 KB queue (186 drops). Its loss is no congestion event. The cap returns to 129,536, which is
still above a turn's drain, so the queue refills and the first short loss drops 152 more (338 before the first
reduction, against the 50 us host's 194). The window is 1.1 MB at an empty queue and 1.64 MB at that loss, since the
cap, not the window, holds the flight. The later 115 and 91 drops follow from it.

**Arm (version 12, not landed).** Trains of a round that outran a turn's drain teach the cap that drain without a
loss, and a failed probe's drain falls back no higher than it. Rows are rate MB/s and drops, version 11 first:

| variant | 750 us | 1 ms | 60 Hz | 60 Hz 5% | 500 us 5% |
|---|---|---|---|---|---|
| version 11 | 119.99, 544 | 119.97, 61 | 11.90, 218 | 11.98, 104 | 119.80, 239 |
| a: delivery sample x mean turn, 7.8 window rule | 120.63, 0 | 120.22, 0 | 7.65, 0 | 4.68, 0 | same |
| b: largest per-turn ACKed bytes, round pair, rule | 120.84, 0 | 120.76, 0 | 12.01, 0 | 11.84, 0 | 120.56, 229 |
| c: as b over 8-turn windows | same as b | same | same | 11.98, 0 | 120.52, 227 |
| d: fastest per-turn rate x mean gap, no rule | 120.84, 0 | 120.76, 0 | 12.01, 0 | 11.96, 0 | 120.40, 73 |

50 us and 500 us exact are unchanged throughout. In a, the sample read 97,152 bytes a 60 Hz turn (the mean of the
64,768 and 129,536 trains across the doubling) and ratcheted the cap. b failed 4 of 454 cases: the jittered 1 ms host
53 to 90 drops and 0 to 2 reductions (never run without the rule: unattributed) and two `Flow` rate rows (2196 passes
without the rule). d, the saved arm, keeps three reds: the jittered 1 ms host stays at version 11's 53 drops while the
exact one falls from 128 to 0 (lines 716 and 717); datagrams 114.2 against the stream's 120.6, both up from version
11's 112.3 and 113.9 (NewReno; line 1487); the served jittered 60 Hz host 8.48 MB/s against 11.97, as an empty queue's
train acked after a long gap reads slow over the mean gap. Over 256 MiB, d's 750 us host leaves slow start at 1.69 s
with 1.83 MB (3 reductions, 8 drops) and its 1 ms host is still in slow start at 1.73 MB: RFC 9002 7.8's window rule
joins the next arm. Kept in `~/cerid-track-c-build/arms/`: `2026-12-05-v12-turn-drain-lesson-and-trace.diff` (d and
the trace harness), `2026-12-05-v12-arm{2,3,4}.py` (b, c, d) and `2026-12-05-trace-join-tj.py`.

## Next

1. CI: the first run holding 1acc2e99 and bbf7b95e (MSVC, ARM64, ASan, TSan on the new cases), the ring case on TSan,
   the board check's time on hosted public-checks, win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches): the open trade (held ends by distance since the repair, flight against threshold, repair
   ACK come); the unbounded shape; the written ACK rule, the second 1 MiB run, the lossy netem and split rows.
3. Rotation, then the other item: BBR (one in three), macOS waits, a coarse host's fair share, single-datagram loss.
4. This chain next: b without the rule; an estimator holding jittered hosts to the mean drain only while a queue stands
   (a train head's RTT a turn over its base); 7.8's rule with the 2196 `Flow` row.
5. Carried: the jittered-host gap, SCReAM's seed 2 rows, the poll set's `WSAPoll` tail, timer cost and wake latency,
   a spurious tail drop's undo.
