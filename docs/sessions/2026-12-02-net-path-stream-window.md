# 2026-12-02: NET-PATH, a stream window that follows the path, and a peer blocked at an older limit

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [credit](../design/network-foundation.md). All runs on this PC
(WSL2 linux-gcc-debug, -release, -public-checks and linux-clang-fuzz; win-debug); no cloud machine.
**CI first:** nothing to fix. 46824516077 (b9108935) is still running with no failed job, and 46849370376 (c4e9fc71)
is pending. Batch 12's follow-up holds: MSVC (win-debug) builds `crd-net-tests` with `CongestionHold`.

## Found

- The board's 20 ms row (netem `delay 10ms` on the loopback, no rate limit, 64 and 256 MiB) moves 49 MiB/s wall.
  The board gives crd-net's arm a 1 MiB receive window maximum and send buffer, where msquic's stream window tunes
  up to its connection window (16 MiB here, `stream_recv.c`) and its send buffer follows its flight. A raised
  receive maximum alone moves 49, a 16 MiB send buffer alone 49, and both 516 and 535 (two runs). msquic read 401 and
  164 on that row in the same two runs, so no ranking is claimed from them.
- On the loopback a 16 MiB send buffer costs: 588 against 626 MiB per CPU-second (996 against 1,101 wall), with equal
  trains (44 datagrams a message), ACKs and waits, so the cost is per byte, the buffer's footprint. A raised receive
  maximum alone costs nothing (626 against 622). The board keeps 1 MiB until the send buffer follows the path.
- A connection case found an engine defect. With a 64 KiB first window and a 4 MiB maximum, at 50 Mbit/s and 50 ms
  (312 KB fill the link), the stream window ran to 4 MiB. Its last doubling came 57 ms after the update before, with
  25 KB more read, answering a STREAM_DATA_BLOCKED the client sent at the limit before that update reached it.

## Landed

- `QuicReceiveWindow::on_peer_blocked(limit)`: a DATA_BLOCKED or STREAM_DATA_BLOCKED naming a limit under the
  latest owes nothing (the update that raised it is on its way or, lost, owed again by its loss), so it neither
  resends an update nor tunes the window. `QuicStreamSet::receive_window(id)` reads a stream's tuned window.
- Now the window stops at 2 MiB, following slow start's peak rate (within 8 times the 312 KB the link holds), and the
  second half moves 96% of the link; held to its 64 KiB first window, 10.7%.

## Evidence

- New cases: the connection case above (`test_quic_congestion.cpp`); the stream set's stale and latest blocked frames,
  both kinds, and `receive_window` of an unknown and a send-only stream (`test_quic_stream_set.cpp`); the window's
  stale block in its unit case. Teeth: with every block counted, all three fail (4 MiB against the 2.5 MB bound).
- crd-net-tests linux-gcc-debug: 1,225 pass, 8 skip; the touched cases pass on win-debug. LLVM-22 tidy is clean on
  every changed source (win-debug and linux-gcc-debug databases).
- crd-fuzz-net-quic-stream: a stale block changes nothing owed (new oracle). Corpus replays clean; libFuzzer 926,445
  runs (seed 20261202, scratch directory) and crd-fuzz-net-quic-stream-set 667,823, all clean.
- linux-gcc-public-checks: the six interop CTests pass (QUIC against ngtcp2, picoquic and msquic, both HTTP/3
  interop tests, quiche among them, and `crd-net-quic-board-check`).

## Next

1. The send buffer tuned to the path: a ceiling above `send_bytes` that grows only when the buffer held the stream
   (full, a writer waiting, nothing unsent), in `QuicStreamSet`, so QMux shares it; a default config accepts writes
   as today. Then the board tunes both, measured on every row.
