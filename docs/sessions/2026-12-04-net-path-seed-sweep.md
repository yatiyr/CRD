# 2026-12-04: NET-PATH, every single-seed bound of three test files on every entropy seed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Operator order: run every single-seed timing or queue bound of
test_quic_pmtu.cpp, test_quic_congestion.cpp and test_quic_connection.cpp over the fixture's four entropy seeds, trace
each failure, never widen a bound without its tooth. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release and -debug, win-clang-cl); no cloud
machine. **CI first:** nothing to fix: 47176114382 (96cd2090) has no failed job, 7 still running; 47207799690 pending.

## Sweep (scratch only: `config_for` offset every seed by k, values printed at each bound)

All 239 cases of the three files ran on each offset. Every timing and queue bound gave one value on all four seeds:

| Case (bound) | Seeds 0 to 3 |
|---|---|
| PMTU mid-transfer fall (110 ms), idle fall (250), canary fall (240), silence datagrams (380) | 101.1, 240, 219, 369 ms each |
| Datagram arrivals (21 or 51 ms), unpinned stream (21 ms), Retry close (30 ms) | 20.0 or 50.0, 20.0, 20.0 ms each |
| Sent-packet storage (136): defaulted, held, connection first/grown; ECN marks (10) | 136, 128, 22/136; 2 or 6 each |
| Flight peak (204,000), SCReAM queue (150,000), 4x SCReAM against CUBIC (72,876) | 188,416; 63,438 to 67,856; 32,432 to 38,320 |
| Rates: credit and first window (25% of 6.25 M), small storage (65%), BBR half (90 to 105%), probed (500,000) | 1.19 to 1.27 M; 3.59 M; 100%; 475,000 |

Five cases failed on seeds they never ran; none on a bound above:

- PMTU silence, stream arm (`silences == 0`), seeds 1 and 2: found in 234 ms by the silence's canary. On seeds 0 and 3
  the server's own probe timeout fires 71 ms after the fall (none on 1 and 2); the client's 1,200-byte reply and its
  acknowledgement find the fall in 174 ms. With the silence off, seeds 1 and 2 find nothing in 2 s: the arm's claim
  was seed 0's luck. Now every seed: found within 240 ms, at most one silence. Teeth: silence off fails the datagram arm
  on all seeds and the stream arm on 1 and 2; a silence two probe periods late (429 and 294 ms) fails the same six.
- Client migration (entropy 3 against path seed 1): both transfers ended at 1,052 ms, the move's validation at 1,078 ms.
  Now 4 entropy by 3 path seeds: run until both end and socket 0's path is gone, no validation failure. Teeth: a
  deadline of one probe period fails that combination; a kept fallback path fails the first.
- LEO wrong schedule (`off.handover_losses == 0`), seed 0 under BBR: 2 losses, both queue drops inside the shifted
  windows. The filter now counts the covered datagrams the queue dropped and the handovers took (`handover_covers` on
  the schedule): every seed and algorithm keeps exactly those (aware 47 to 53 taken, off 0 or 2 dropped). Teeth: every
  packet covered or guards eight times wider fail all 8 runs.
- Not yet held (next): SCReAM through a handover (`aware.elapsed <= blind.elapsed`, seed 0: 14,350 against 14,345 ms,
  155 against 134 reductions) and the learned schedule (`2 * after <= aware + blind`: 38 against 34 on seed 0, 42
  against 41 on seed 1).

Debug: the LEO case takes 42.9 s with four seeds (all lanes keep them; CTest allows 3,600 s). Release: 239 cases pass;
debug `[handover],[client-migration],[quic-pmtu]` 65 pass; win-clang-cl builds with no warning and passes the three;
LLVM 22 tidy clean on both files.

## Next

1. The two LEO comparisons above: trace each over the four seeds and hold it from its mechanism.
2. The bulk gap against msquic: the client's next per-packet cost (write_packet's own 7.0%, write_streams 4.4%).
