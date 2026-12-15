# 2026-12-15: NET-REACH, the TURN host's streams under the fuzz target

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 8](../design/network-foundation.md#turn-host).
Follows [the TURN host's TCP listeners](2026-12-15-net-reach-turn-tcp-listeners.md). RFC 8656 sections 3.1 and 12.5.

- **CI:** nothing from this track. The jobs that newly finished in 49356378314, 49361704803 and 49345283747 fail only
  on the register's Sudan entry, plus registered TP-5 (mikktspace) on linux-gcc-asan. No finished run includes
  55d374698 yet. 49370813573 has started jobs, so I dispatched and cancelled nothing.
- **Scripted streams:** `ScriptedPoller` (datagram_poller_fixture.hpp) is now a `SocketPoller` with scripted
  listeners and connections. Connections can wait for an accept or be refused one, and the peer's end can come alone
  or with the last bytes. Reads can be cut anywhere, and a peer can reset. Writes can be short, Busy, take nothing, or
  be refused for good. The bytes a connection took are split back into TURN messages.
- **The fuzz target:** with a TCP listener (high bits of the configuration bytes, so the committed inputs keep their
  meaning) the second client allocates over a connection, and strangers' connections carry bytes, over-long headers,
  padding and Binding requests. The oracles are in the target's header. Every Binding request a stranger sent whole
  must be answered, before its FIN and once writes are free again. That is the answer's-room oracle.
- **Five host defects fixed (S87 decision 8):**
  - The host's end gave every connection a FIN without writing what it held.
  - The client's end gave a FIN after a message the socket had only partly taken.
  - Room was asked for whenever bytes were queued. That broke SocketPoller's contract and cost two interest changes
    per answered request.
  - A connection served twice in one turn (waiting, then readable) got two budgets.
  - After the client's end, whole messages still waiting were dropped. They are now handed on before the close. Only
    a stream that reports its end with its last bytes reached this (`StreamResult` allows it).

## Evidence

- linux-gcc-debug: `[turn-host]`, `[socket-poller]`, `[udp-poller]` and `[turn]` pass (75 cases), plus 20 seeds and
  the committed corpus (22 inputs). The lane's `crd-no-*` and `crd-check-*` guards pass, except `crd-check-registers`
  (Sudan): 21 of 22.
- linux-gcc-release (LTO): builds with no warning and passes the same tags. win-debug (MSVC) and win-clang-cl pass the
  first three tags (36 cases) and the corpus; MSVC passes the first two under `CRD_NET_STREAM_QUEUE=afd` and `=0`
  too. The pinned clang-tidy (LLVM 22.1.8) reads all five changed sources clean.
- New case (six sections): the budget's carry, a connection served twice in one turn, the client's end behind three
  requests (alone and with the last bytes), the listener's 100 ms rest, a refused write, and the FIN rules.
- Eleven mutants, each failing a seed or a case: FIN at release; FIN at the client's end; no rest; a failed write
  ignored; settle dropping the carry; room asked for queued bytes; a budget per serve; the spare kept; no setup bound;
  closing on the end with messages waiting; the 4 KiB reserve on answers too.
- libFuzzer (linux-clang-fuzz, -seed=17, 520 s, twice): one harness fault, adopted as
  `a0cb265886d781804eeb4f5402b920ed21459e1d`. The script delivered bytes after the peer's FIN, which a real peer never
  sends; the fixture now refuses them. The second run had no failure in 58,319 executions.
- No board: the UDP relay path is unchanged, and only stream-connection code moved.

## Next

A no-spin oracle for streams, and `socket_poller.hpp`'s "the peer's end always is" (reported) checked against each
ready-set host. Then a bound on connections per source (T13), the client over a stream, then TLS and DTLS.
