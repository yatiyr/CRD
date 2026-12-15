# 2026-12-15: NET-REACH, the connection under a stream client

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S86 decision 8](../design/network-foundation.md#turn-client).
Follows [TURN's client over a stream](2026-12-15-net-reach-turn-client-stream.md).

- **CI, one red from this track, already gone at HEAD.** Push run 49501507062 (0aad82b54): linux-gcc-release's LTO
  link of `crd-fuzz-net-turn-host` failed with `-Wstringop-overflow` on the stream op's byte loop
  (`fuzz_turn_host.cpp:508`). 53cde7050 had replaced the loop with `take()`. Teeth: with the old loop restored,
  this PC's linux-gcc-release (GCC 13.3.0, as the runner) reproduces the error; HEAD links clean. Every other red in
  49501507062 and 49399653981 is the register's Sudan entry, macOS's wait cases read last batch, or registered TP-5.
  S/RES/2841 (adopted 2026-12-11) is still not read: a web fetch of the UN library's search page got 403, a direct
  query was refused by this session's permission check, and `register-review.py` was not run, so the entry stays red
  as the guard wants it. 49399653981 still runs: nothing dispatched or cancelled.
- **Landed (S86 decision 8):** `TurnStream` (turn_stream.hpp), one client's 5-tuple over a `StreamPoller` slot:
  requests held while connecting (the making counts toward Ti), `turn_frame` reading with messages past
  `receive_bytes` read past by length and `Invalid` reset, whole padded writes with `requests` x `kTurnRequestBytes`
  kept for requests and data dropped whole, a request with no room ending the connection (`Refused`), every whole
  message handed on before the server's end or a read error, interests changed only when room or a blocked write
  changes them. No per-datagram path changed (nothing in the UDP hosts or QUIC), so no board run.

## Evidence

- `test_turn_stream.cpp` `[turn-stream]` (11 cases, 527 assertions): S86's client over `TcpPoller` against the server
  host's TCP listener (Allocate queued while connecting, Send, Data, ChannelData both ways padded, an hour of
  refreshes with no retransmission, each minute's requests answered before the clock moves, the delete and a FIN the
  host frees); the host's end ending the allocation `Closed`; a refused connect; a connect never made ending at Ti
  exactly, reset; over pipes: writes after the connection, messages split at every byte, oversize STUN and
  65,535-byte ChannelData read past, five kinds of invalid bytes, FIN and reset ends with a cut message, backpressure with the request's room, `Refused`, a failed
  write, reopening, the bounds and refused storage.
- Six mutants each fail cases: zero padding, no request room, no read-past, FIN on `Invalid`, an end dropping what
  was read, a write error ignored. A seventh (writing on a connect reported without room) was equivalent under the
  seam's contract; the redundant readiness it covered was removed.
- `crd-fuzz-net-turn-stream` (new; seven seeds): on the final source a 407 s search on linux-clang-fuzz-search ran
  301,030 executions, corpus 7 to 588, no artifact (searches before the operation byte's decoding was fixed, its
  flags having changed the operation, found none either). Its seeds alone fail four mutants (no request room,
  nonzero padding, no read-past, an end dropping what was read); the last needed the `whole-then-fin` seed.
- Lanes: win-debug in all three ready-set arms; win-clang-cl; linux-gcc-debug three runs, plus the TURN tags (74
  cases); linux-gcc-release (LTO, GCC 13.3.0): no warning in `crd-net-tests` and both TURN fuzz targets, after it
  caught the same `-Wstringop-overflow` in the new target's raw-byte loop (now `Input::take`, as 53cde7050 did).
  clang-tidy 22.1.8 reads the four new sources clean; clang-format applied. The guard CTests (`crd-check-*`,
  `crd-no-*`, the corpus) on win-debug and linux-gcc-debug and the two Windows ready-set arms as CTests fail only
  `crd-check-registers` (Sudan). linux-clang-tsan: `[turn-stream]` 12 runs, four at once, clean. No ASan tree here.

## Next

`IceHost` over stream servers: the `TurnStream` slots waited on beside the loop's sockets through the one wait
handle (the address watch holds it now), each connection bound to its base's address, and `IceRelay`'s stream rules
(no TCP `mapped()` as server-reflexive, no Binding fallback on 486 or 508, padded in-place ChannelData, `Closed` told
and reset). Then TLS and DTLS. Also open: S/RES/2841 for the Sudan entry, the unreproduced TSan red (row
Remaining), macOS's first runs of the kqueue reference and of the rewritten wait-for-room cases, and the first hosted
compile and runs of `turn_stream.cpp` and `test_turn_stream.cpp` (macOS's kqueue `connect()`, ARM, TSan, ASan).
