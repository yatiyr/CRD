# 2026-12-05: NET-PATH, a held writer's end reads the largest threshold the peer may hold

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md). Follow-up 2 of [the held-writer note](2026-12-05-net-path-held-writer-asks.md).

**Landed (bbf7b95e).** `clocked_by_acks` read the newest ACK_FREQUENCY's threshold, but a lowered threshold is not in
force until its frame arrives (draft-ietf-quic-ack-frequency-14 section 7). Both its uses (the flight and the
distance since a repair) now read `peer_ack_threshold()`. That is the newest acknowledged frame's threshold or the
largest of every newer one's, 1 before any ask, tracked as the probe timeout's delay is. `AckAsk` gains
`acked_threshold` and `flight_threshold`, and the ledger record carries the threshold in its unused `length` field.

**Oracle.** At every client datagram, `AskWatch` checks that `peer_ack_threshold()` is at least the server's actual
threshold, in the ask case and the three held rows. The ask case also checks that the bound settles to the server's
threshold on rows that end below their peak: the 4 ms path goes from 31 to 15, the lossy 50 ms path from 15 to 7.

**Teeth.** These mutations fail:
- reading the newest sent threshold: `threshold_covered`, 5 checks;
- never clearing `flight_threshold`: the settled check, 2;
- leaving `length` unset: 17 checks.

Reverting either use to the newest sent threshold passes `[ack-frequency]`, so the uses have a contract oracle but no
behavioural teeth. The held rows do lower their threshold (12 datagrams below the peak on the 8 KiB row, 397 on the
128 KiB row), and reverting the bound changed no count on any row:
- the held rows: 1,208,297, 1,198,797 and 1,199,035 B/s with 1, 509 and 4 IMMEDIATE_ACKs;
- the 200 ms ask row: 698 ACKs, 23 asks and 1,064,462 B/s.

**Proof.**
- linux-gcc-debug crd-net-tests: 1,305 cases, 8 skipped. Its 18 guards pass. `crd-check-diag-runbooks` passes on the
  fully built win-debug tree; on this partly built lane tree it read 38 tests in executables that were not built.
- Both corpora replay clean, and libFuzzer quic-connection ran 300 s at seed 61 (15,387 runs) clean.
- win-debug `[ack-frequency]` passes; LLVM 22.1.8 tidy is clean; clang-format 20.1.8 changes no added line.

The window arm `arms/2026-12-05-window-starved-peer-v2.diff` still applies. The `-with-ack-clock` copy does not: it
bundled the clock that 1acc2e99 landed.

## Next

1. CI: the first run holding 1acc2e99 and bbf7b95e (MSVC, ARM64, ASan, TSan on the new cases), the ring case on
   TSan, the board check's time on hosted public-checks, and win-debug-scalar's DX12 curve case.
2. The rotation slot: this batch was the bulk gap's second, and the poll set took the last rotation. It goes to the
   startup-loss chain, the first slow start of the 750 us and 500 us hosts.
3. Bulk gap, after that:
   - the open trade first: count the 200 ms row's and the 128 KiB rows' held ends by distance since the repair, flight
     against the threshold, and whether the repair's ACK had come;
   - the unbounded shape and its fewest follow-ups;
   - the written ACK rule (flag, lost-report case, 5 to 8%), the second 1 MiB run, the lossy netem and split rows.
4. Carried: BBR (one in three), the jittered-host gap, SCReAM's seed 2 rows, the poll set's `WSAPoll` tail, timer
   cost and wake latency, macOS waits, a coarse host's fair share, and the single-datagram-loss response.
