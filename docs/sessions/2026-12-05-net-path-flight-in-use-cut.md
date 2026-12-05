# 2026-12-05: NET-PATH, the byte-paced step's second cut traced to a reduction from an unused window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two, item 3 of the
[step-trace note](2026-12-05-net-path-step-credit-brake.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47510340585 (a74fa84b) has no failed job (11 running); 47514834890 is queued.

**Cause (traced, loss and reduction prints in the window controller; executor case, 1 ms host, 1 MiB, CUBIC exact).**
The step's first two cuts start from a window 2.25 and 1.6 times the flight in use (the largest of this round and
the last): 1,876,320 over 834,624 at 1205 ms, 1,331,092 over 833,152 at 1322 ms. The pacer held every round (train cap,
never the window), so the window grew past the 1 MiB credit. The 1322 ms cut to 931,764 left room over the 836,096
flight on a 774 KB path: the sender kept filling the queue (drops 184 to 192), and one packet sent at 1323 ms, after
the period's start, was lost at 1330 ms and opened the second period. RFC 9438 section 4.6 reduces from flight_size,
and an implementation that uses cwnd "MUST use other measures to prevent cwnd from growing" over the flight.

**Arm (version 12: reduce from the flight in use where the window is above it, every window controller).** Executor
case, MB/s / drops / reductions (whole run passes under both arms):

| row | v11 | v11 + step | v12 | v12 + step |
| --- | --- | --- | --- | --- |
| 1 ms 1 MiB CUBIC exact | 119.7/128/0 | 116.2/192/3 | 119.7/128/0 | 120.5/144/1 |
| 1 ms 1 MiB jittered (CUBIC) | 118.8/53/0 | 112.8/82/1 | 118.8/53/0 | 112.8/82/1 |
| 60 Hz exact, served, served jittered | 218, 213, 172 drops | 208, 389, 379 | 101, 103, 97 | 103, 220, 220 |
| 500 us, 500 us jittered, 750 us, 50 us 10G | 309, 239, 544, 298 drops | | 164, 165, 339, 151 | 164, 165, 339, 151 |
| 500 us exact rate (second half) | 123.1 | 124.0 | 120.1 | 120.1 |

The 500 us row's rate is the second half's: both arms' first transfer empties on turn 581 (1290.7 ms), so the whole
transfer took the same time; only where the half fell moved. **Held:** the full `[net]` run fails 26 assertions in 11
cases (HEAD: none). Pins of the old arithmetic (window/2 cases at test_congestion 945-973, 1342, 1432-1447, 1540;
test_prague 296) need no engine change. Behavioural reds: the Flow grid's 1 Gbit/s 20 ms 256 KiB row (NewReno 65.3%,
CUBIC 84.6%, bound 85%), the version 7 restart pin (0.03% and 0.08% under), the PMTU fall (113 against 110 ms) and
canary (318 against 240 ms, 7 held), ACK_FREQUENCY's `lowered >= 2` (1) and SCReAM beside CUBIC (93 against 98).
On the 20 ms row version 11's first two cuts (to 8.47 and 4.24 MB over a 2.79 MB flight) did not reduce the flight;
its third did (flow order inferred from the trace's clock, not marked). The PMTU and SCReAM causes are not traced.
The new unit case (each cut, the round before, a full window, the minimum, CE, a Retry, the undo) was not built.
Saved: `~/cerid-track-c-build/arms/2026-12-05-flight-in-use-reduction-and-loss-trace.diff`. This arm and the
turn-drain arm both call themselves version 12; whichever lands first takes it.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12);
   the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 (MSVC, ARM64, ASan, TSan, win-tidy).
2. Bulk gap (next batch): the jittered 1 MiB row (112.8 against 118.8, one reduction, not a second cut) and the 60 Hz
   rows' extra drops under the step; then the flight-in-use arm's reds (the 20 ms Flow row traced by path, the PMTU
   fall and canary). Then land the step with its unit cases (a read past the share, a blocked update under it, a
   window the step does not divide, RTT 0, the division never reached at window 0) and `fuzz_quic_stream`; then the
   written rule's asking row, `lowered >= 2`, SCReAM and the held writer.
3. Rotation: BBR (one in three, a new oracle; targets: Startup at or under 225 KB on the replay with its floor and the
   25/60 shape at 94%, real rows 5 of 5, 180 interop rows twice, bound lifted); ACK_FREQUENCY on by default; macOS
   waits; a coarse host's fair share; single-datagram loss. Turn-drain chain: the served row first, a turn-quantised
   gate base, an unbiased per-turn drain, then 7.8's rule with the 2196 `Flow` row and b without it; untraced there:
   the 500 us jittered row under the gate, why a cap one datagram short halves 60 Hz, rounding down's 750 us 119.33.
4. Carried: the jittered-host gap (closes with the step); the dark path's 1.43 s to clear; the client's system time
   per call; the unbounded shape; a second 1 MiB run; the lossy netem and split rows; the 200 ms row's asks and room
   arm; SCReAM's seed 2; the `WSAPoll` tail; timer cost and wake latency; the tail drop's undo.
