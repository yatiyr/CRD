# 2026-12-15: NET-REACH, a connection counts against its source again when its allocation ends

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 12](../design/network-foundation.md#turn-host).
Follows [one source cannot hold every TURN connection slot](2026-12-15-net-reach-source-setups.md).

- **CI:** nothing from this track. The jobs that finished since the last read (49399653981's android, linux-arm64
  and repository checks; 49370813573's and 49361704803's remaining Windows, Linux and ARM jobs) fail only on the
  register's Sudan entry, plus registered TP-5 (mikktspace) on linux-gcc-asan. The macOS fine-wait red is
  49399653981's, pinned to 6e8498e9f, before f1285abaa's kqueue reference: no run has that reference yet. 49399653981
  has jobs started, so nothing was dispatched or cancelled. The UN Digital Library answered 403 to a search for
  S/RES/2841 (2026); the entry is not written from the press release.
- **Defect (T13):** decision 11 counted a connection only until its first allocation, so a source with credentials
  that allocated and released on each connection in turn held every slot.
- **Fix (decision 12):** an allocation's end marks its connection (`recount`) and lists it; at the turn's end
  (`settle()`), once the server's answer is queued, it counts again, or, its source holding `source_setups`, closes
  (`source_closed`): a FIN when its socket took all it holds, a reset otherwise. Never inside the server's callback (a
  Refresh of lifetime 0 ends it within `on_client`); a connection at its client's end is not counted again (it closes
  within `stream_drain_ns`). Accept is off the per-datagram path: no board.

## Evidence

- Cases: over loopback, a release under the cap counts the connection again (the next refused); allocated again it
  is off the count; a release with the source at its cap gets the delete's answer, then a FIN; an expiry does the
  same. On the scripted poller (a stream client added to `ScriptedClient`): an answer the socket took in part means a
  reset; a delete read with the client's end drains, its answer then a FIN, and is never closed past the cap.
- Fuzz: the cap oracle now reads the server's current allocations (it read "ever allocated", which HEAD's behaviour
  passes); a new close watch on the scripted poller checks, at each `source_refused` or `source_closed` close, that
  `source_setups` other connections of its address are open without an allocation, that a closed one is not at its
  client's end and holds none, and that its FINs are the only ones before a client's end. Seed `tcp-source-release`.
- Mutants (each fails): no recount (HEAD's behaviour: 7 unit assertions, the new seed's cap oracle), a recount that
  never closes (5, the cap oracle), a close under the cap (6, the close oracle), a reset instead of a FIN (3), the
  client's-end guard removed (6).
- win-debug: `[turn-host]` on all three arms (best, `afd`, `0`; 32 cases), `[turn]`, `[socket-poller]`,
  `[stream-poller]` and `[udp]` (84 cases), the corpus (30 inputs); win-clang-cl: `[turn-host]` and the corpus.
  clang-tidy 22.1.8 clean on the three changed sources; clang-format changes no added line.
- linux-gcc-debug: `test_turn_host` (32 cases), `test_stream_poller`, `test_socket_poller`, `test_stream_socket`,
  `test_udp_ring` and `[turn]` pass without `[.netns]` (WSL has no root), as do the corpus and the `crd-no-|crd-check`
  guards but Sudan's; linux-gcc-release (LTO): no warning, `[turn-host]` and the corpus pass.
- Fuzz search (linux-clang-fuzz-search, 500 s a seed): seed 17 ran 193,407 executions with no finding; seed 29 found,
  after 96,249, a false red of the drain oracle (pre-existing since decision 11): a stranger's connection closed with
  its FIN after its answers, and in the same turn a connection its source refused was taken into the freed slot and
  reset, which the oracle counted as the first connection's reset. The close watch now counts each slot's refusals
  apart, and the input joins the corpus (`44cedbb1`). Again after the fix: seeds 17 and 29, 199,078 and 202,651
  executions, no finding; the corpus (31 inputs) passes.

## Next

The first macOS run of the kqueue reference (the next complete run that includes f1285abaa), then the TURN client over
a stream, then TLS and DTLS. Still open: S/RES/2841 (2026) in the UN's library for the Sudan entry, and the TSan
`test_udp_ring.cpp:680` failure of 2026-12-12 not yet reproduced.
