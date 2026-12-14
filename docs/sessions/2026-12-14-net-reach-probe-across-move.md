# 2026-12-14: NET-REACH, a probe in flight across a move, and a relayed socket's close under a live connection

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic). Tests
only; no engine source changed, so no board run.

## CI

- 49200743697 and 49211649457: all 27 failed jobs read. Each fails only the register's Sudan entry
  (`crd-check-registers`, `crd-repository-tools`, `crd-comply-sanctions-import`); public-checks died in `apt-get`
  (403 from packages.microsoft.com). S/RES/2841 is still HTML in ODS.
- 49200743697's linux-clang-arm64-debug log stops at test 3,682 of 5,037 (partial; no reading). Its twin in
  49211649457 fails only the register.
- macOS passed in both runs; the ICE-restart move case passed on 8c41ef47f. linux-clang-tsan is still running in one
  run and queued in the other.
- 49237617295 (8e535485f) was cancelled, so it gave no reading. 49240238187 and 49220329508 are still queued.

## What landed

- **A probe in flight across a move** (`test_quic_congestion.cpp`). The client's datagrams over 1,400 bytes are lost,
  so the first path is still searching when the second socket is proven. The move leaves with a 1,336-byte probe in
  flight, and the path moved to carries nothing over its base.
  - The probe's late acknowledgement leaves the new path at 1,200 bytes.
  - Mutant: with `Events::on_acked`'s `on_path` return skipped for probes, the new path takes 1,336, and the case fails.
  - `client_record` (the client's packet by its tag) is now one helper that both watches share.
- **A relayed socket's close under a live connection** (`test_quic_client.cpp`). The stand-in's allocation goes and
  its TURN server relays nothing. For 2 s every datagram is counted dropped at the relay, and none reaches a socket
  beyond what was wrapped before the close. A move to the direct socket then completes the transfer.
  - Two mutants (a dropped datagram sent unwrapped from the set's socket; relay drops left uncounted) fail only this
    case of the 15 `[relayed-quic]` cases.
  - A real IceHost session's end was already proven: consent refuses the connection's next datagram. Still owed (a
    dated Remaining item): the real IceHost when the allocation ends while its session stands.

## Evidence

- linux-gcc-debug (WSL): `[client-migration],[relayed-quic],[quic-pmtu],[path_control]` passed 86 of 86, three runs at
  HEAD. Before a whitespace-only reformat, `[quic-connection],[quic-pmtu],[path_control]` passed 269 of 269 and
  `[quic-client],[relayed-quic],[client-migration]` 57 of 57. Debug only; release and the other platforms are CI's.
- The `crd-no-*` and `crd-check-*` guards pass, except the register. clang-format leaves the added lines as they are.

## Next

CI: 49240238187, 49220329508, and linux-clang-tsan in 49200743697 and 49211649457. Then NET-REACH's Remaining, in
row order: the real IceHost close above, then a restored base resuming its allocation by Refresh.
