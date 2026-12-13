# 2026-12-13: NET-REACH, a connection's move between a direct and a relayed pair

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach); design: [S92 decision 4](../design/network-foundation.md#relayed-quic).

## CI

- 49115212829 (fbf7c8802): every failed job fails on the register's Sudan entry (S/RES/2841 is still unpublished: ODS
  returns HTML). Two jobs also fail the relay-only case under `crd-net-udp-recvmmsg`, on linux-gcc-release and
  -relwithdebinfo. Their echo ended before the ChannelBind, as S92.5 allows, so `relayed_wrapped != 0` failed.
- The fix: the case now asks that the datagrams went through the relay, and its ping, a second later, carries the
  ChannelData claim. 30 release runs of `[relayed-quic]` pass.

## What landed

- `QuicPathLimits`: every path takes its socket's sizes as it starts. This covers the first path, a validated move
  and a multipath path. A relayed path writes at most the host's largest datagram less 4 bytes and starts at what both
  legs carry. It never probes.
- On a host with a relay, each datagram is written behind 16 bytes of room, with the header in the last 4. The queue's
  slots are a multiple of 16, so a direct path keeps 1472 bytes and its alignment. Each relayed socket is held with
  the socket under it.
- `crd-quic-board --relay-paths`: the guarded arms' QUIC hosts take their IceHost as their relay.

## Evidence

- Real loopback sockets through S85's server: two ICE restarts move a guarded connection from direct to relayed and
  back. The relayed path sends no probe and its ceiling is at most 1468. The direct path's search returns. Nothing is
  refused or dropped.
- Simulated network, one slot per socket: the relayed path's probe waits behind a backed-up TURN socket. Both ends
  validate the path, the connection moves there and back, and the direct search reaches 1472 bytes.
- Five mutations each fail a case: room only while the active path is relayed, no limits, no room in the slot, a
  restart keeping the old sizes, and the held mask only for the active path.
- The whole win-debug net suite passes (1525 cases, six shards), and `[relayed-quic]` passes 10 of 10 on
  linux-gcc-release. No GCC warning; tidy is clean.
- Loopback board, linux-gcc-release, HEAD against 844497ba5 with `--guarded 64 --baseline-guarded --relay-paths`,
  best of five interleaved rounds. Run 2 swapped the programs.
  - With 4 bytes of room and 1476-byte slots, the fixed 64 KiB rows cost 1.8% to 3.2% in both runs.
  - With 16 bytes of room, every row is within 2%:

| row | run 1 head / base | run 2 head / base |
|---|---|---|
| 1 MiB, unguarded | 824 / 835 | 859 / 846 |
| 1 MiB, guarded, relay attached | 849 / 826 | 857 / 824 |
| fixed 64 KiB, unguarded | 495 / 499 | 505 / 505 |
| fixed 64 KiB, guarded, relay attached | 489 / 494 | 498 / 495 |

## Next

A ChannelBind that failed is retried while its pair is selected. The relayed rows go on the board.
