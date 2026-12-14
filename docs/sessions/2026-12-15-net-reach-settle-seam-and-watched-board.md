# 2026-12-15: NET-REACH, a ring receive ended by a real error, and the watched guarded board

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Closes the two items
[the stream board](2026-12-13-net-reach-stream-board.md) left. Follows [TURN's stream frames](2026-12-15-net-reach-turn-stream-frames.md).

- **CI:** nothing from this track. The newly finished reds (49345283747's win-arm64-debug, the Windows repository
  checks of 49356378314 and of schedule run 49361704803) fail only on the register's Sudan entry
  (`crd-check-registers`, `crd-comply-sanctions-import`, `crd-repository-tools`). 49397897788 and 49383825860 still
  read queued although the operator cancelled them. Nothing was dispatched or cancelled.
- **Ring error seam.** `UdpSocket::test_refuse_receive` (asserts builds, Linux) replaces the ring's receive with a
  multishot recvmsg that lacks its buffer group. The host refuses it with EINVAL (22, printed once). A new
  `[udp]` case checks three things. A wait reports readable for that end, both the socket's own wait and a set of
  two, and a second wait does too. A receive that fills its one slot with the datagram queued ahead leaves the
  error for the next call, which returns `Failed`. After that the receive is armed again.
- **Watched board.** `crd-quic-board --watch 1` (guarded only) gives each end's IceHost a `HostAddressWatch` on the
  host's notices, so every wait of the loop is the set's wait on the socket plus the watch's handle.
  `quic_board.py --watch` adds `crd-net, guarded and watched` beside the guarded arm. The board fails an end that
  reports `watching` other than 1, no `watch_reads` or any `bases_lost`, so the two arms differ in their waits
  alone. `test_quic_board.py` has two new cases; dropping the check fails four subtests.

## Evidence

- Mutants, each failing the new case: `quiet()` counting a current receive's error as quiet (settle consumes it: 7
  assertions), and `settle()` returning reports alone (every wait misses its error and datagrams: 24 cases).
- Board on WSL (linux-gcc-release, msquic tree), guarded and watched against guarded in one build, MiB per CPU-second
  at both ends, best of five interleaved rounds. The bound was fixed before reading: the two-run 2% rule.
  - 1 MiB: 840/834 and 827/815.
  - Fixed 64 KiB: 498/499 and 496/496.
  - Every row is level. The board (`--check` included) passed every end's watched check.
- linux-gcc-debug: `[udp]` 10 times over (43 cases), the lane's `crd-check-*` and `crd-no-*` guards and
  `crd-net-udp-recvmmsg` (only `crd-check-registers` red: the Sudan entry). linux-gcc-release: `[udp]` passes with
  the seam and the case compiled out, no warning. win-clang-cl and win-debug build `crd-net-tests` with no warning,
  and win-debug passes `[udp]`.
- LLVM 22.1.8 tidy is clean on udp.cpp, udp_ring.cpp, test_udp_ring.cpp and cerid_quic_board.cpp, against both the
  Linux and the Windows compile databases.

## Next

TURN over TCP and TLS between client and server: the server host's stream listeners in one wait with its UDP
sockets. A `StreamPoller` and a `DatagramPoller` share one host wait, the way `ReadySet` nests. Each connection gets
bounds: a send buffer that drops whole messages only, partial frames, idle connections, and connections without an
allocation. Then the client over a stream, then TLS and DTLS.
