# 2026-12-05: NET-PATH, a held writer's end reads the largest threshold the peer may hold

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md). Follow-up 2 of [the held-writer note](2026-12-05-net-path-held-writer-asks.md).

**Landed.** `QuicConnection::clocked_by_acks` compared the flight and the distance since the last repair with the
newest ACK_FREQUENCY's threshold. A lowered threshold is not in force until its frame arrives, so the bound is now
`peer_ack_threshold()`: the newest acknowledged frame's threshold, or the largest of every newer one's, and 1 before
any ask (draft-ietf-quic-ack-frequency-14 section 7). The probe timeout's delay is tracked the same way. `AckAsk` gains
`acked_threshold` and `flight_threshold`, kept at the same three sites as the delay pair. The ledger record carries the
threshold in its unused `length` field, which is under `kQuicAckRequestPackets`, so `SentFrame` does not grow.

**Oracle.** `AskWatch` now checks, at every client datagram, that `peer_ack_threshold()` is at least the server's
actual `ack_rule().threshold`. The ask case and the three held rows use it. The ask case also checks that the bound
settles to the server's threshold once nothing is in flight, on rows that end below their peak (the 4 ms path goes
from 31 to 15, the lossy 50 ms path from 15 to 7).

**Teeth.** Three mutations fail:
- reading the newest sent threshold fails `threshold_covered`, 5 checks;
- never clearing `flight_threshold` at the newest ACK fails the settled check, twice;
- leaving the record's `length` unset fails 17 checks.

The two use sites, reverted one at a time to the newest sent threshold, pass every row. The bound changes no row:
- the held rows read 1,208,297, 1,198,797 and 1,199,035 B/s with 1, 509 and 4 IMMEDIATE_ACKs;
- the 200 ms ask row reads 698 ACKs, 23 asks and 1,064,462 B/s.

On an in-order path a lowering ask leaves before the end's packet and is in force when that packet arrives. The held
rows never lower their threshold after confirmation, and on the rows that do, the flight sits above the old threshold.
The bound matters only when a lowering ask is lost within the last packets of a held end, fewer than the reordering
threshold's 3, with the flight between the two thresholds. No row reaches that.

**Proof.**
- linux-gcc-debug crd-net-tests: 1,305 cases, 1,297 passed, 8 skipped.
- The 18 source guards pass. `crd-check-diag-runbooks` fails only against tests in executables this lane tree did
  not build (38 findings, no runbook touched).
- Both fuzz corpora replay clean. libFuzzer on quic-connection: 300 s, seed 61, 15,387 runs, clean.
- win-debug (MSVC): `[ack-frequency]` passes.
- LLVM 22.1.8 tidy is clean on both changed sources. clang-format 20.1.8 changes no added line (no 22 on this host).

**User decision recorded (2026-11-01):** "approve the downloads we need to do everything properly, I will contect a
lawyer later! DO NOT BLOCK ANYTHING CONTACTING A LAWYER IS ... HARD! I WANT NETWORK PART TO BE COMPLETE AND PROPERLY
DONE AND GOLD STANDARD AND ELITE".

## Next

1. CI: the first run that holds 1acc2e99 and this commit (MSVC, ARM64, ASan, TSan on the new cases). Then the ring case
   on TSan, the board check's time on hosted public-checks, and win-debug-scalar's DX12 curve case.
2. Bulk gap batch two. First the open trade: count each held end of the 200 ms row and of the 128 KiB rows by its
   distance since the repair, its flight against the threshold, and whether the repair's ACK had come. Then:
   - the unbounded shape's counts, and the fewest follow-ups per block that clear the stall;
   - the written ACK rule: delete the flag, reshape the lost-report case with teeth, re-measure the design doc's 5 to 8%;
   - the second 1 MiB run, a lossy netem row and the split row;
   - `pace` only above 3%.
3. Carried items:
   - the startup-loss turn (the 750 us and 500 us hosts' first slow start);
   - BBR, within its one in three;
   - the jittered-host gap, and SCReAM's seed 2 rows;
   - the poll set's first tail after a sleeping `WSAPoll`, its 1-idle timer cost and its wake latency;
   - macOS sub-millisecond waits, a coarse host's fair share, and the single-datagram-loss response.
