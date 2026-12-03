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

| Bound | Seeds 0 to 3 |
|---|---|
| PMTU falls: mid-transfer 110, idle 250, canary 240, silence 380 ms | 101.1, 240, 219, 369 ms each |
| Datagrams 21/51 ms, unpinned stream 21, Retry close 30 | 20.0/50.0, 20.0, 20.0 ms |
| Storage 136 (defaulted, held, first, grown), ECN marks 10, flight 204,000 | 136, 128, 22, 136; 2 or 6; 188,416 |
| SCReAM queue 150,000 and a quarter of CUBIC's 72,876; rates (credit 25%, BBR 90-105%) | 63,438-67,856, 8,108-9,580; 19-20%, 100% |

Five cases failed on seeds they never ran; none on a bound above:

- PMTU silence, stream arm (`silences == 0`), seeds 1 and 2: found in 234 ms by the silence's canary. On seeds 0 and 3
  the server's own probe timeout fires 71 ms after the fall (none on 1 and 2); the client's 1,200-byte reply and its
  acknowledgement find the fall in 174 ms. With the silence off, seeds 1 and 2 find nothing in 2 s: the arm's claim
  was seed 0's luck. Now every seed, split by whether the server probed: probed, within 180 ms and no silence; else
  within 240 ms and one; both ways taken over the seeds. Teeth: silence off fails the datagram arm on all seeds and the
  stream arm on 1 and 2; two probe periods late (429, 294 ms) fails the same six; half a period early fails the stream
  arm on 0 and 3 and every datagram arm.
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

Debug: the LEO case takes 42.9 s with four seeds (every lane keeps them). Release: 239 cases pass;
debug `[handover],[client-migration],[quic-pmtu]` 65 pass; win-clang-cl builds with no warning and passes the three;
LLVM 22 tidy clean on both files.

## Next

1. The two LEO comparisons above: trace each over the four seeds and hold it from its mechanism, with the lower and
   local bounds the sweep did not print (`handovers_lost >= 80`, `measured >= 6`, `lock_ns`, the phase offset).
2. The LEO equality (kept equals the covered drops plus takes) follows only as at most from the mechanism: read it on
   the first hosted ARM64, MSVC and sanitizer runs (`handover_covers` has its own cases in test_handover.cpp).
3. The bulk gap against msquic: the client's next per-packet cost (write_packet's own 7.0%, write_streams 4.4%).
