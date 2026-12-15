# 2026-12-15: NET-REACH, a connection counts against its source again when its allocation ends

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 12](../design/network-foundation.md#turn-host).
Follows [one source cannot hold every TURN connection slot](2026-12-15-net-reach-source-setups.md).

- **CI:** nothing from this track. Every job finished since the last read fails only on the Sudan register entry
  (plus registered TP-5 on linux-gcc-asan); the macOS fine-wait red is 49399653981's, pinned before f1285abaa's kqueue
  reference. 49399653981 has started jobs: nothing dispatched or cancelled. S/RES/2841 not checked: the UN Digital
  Library answered this host's search with 403.
- **Defect (T13):** decision 11 counted a connection only until its first allocation; a source with credentials that
  allocated, then released, let it expire or ended the connection with its answers unread, held every slot.
- **Fix (decision 12):** an allocation's end marks its connection; at the turn's end (`settle()`, never inside the
  server's callback) it counts again, or past `source_setups` closes (`source_closed`): a FIN once its socket took all
  it holds, a reset otherwise. A drain ends the allocation itself, so a connection still writing after its client's
  end counts as it drains, under the same cap. Off the per-datagram path (`on_ended`, `settle()`, `drain()`): no board.

## Evidence

- Cases: loopback (a release under the cap counts again; at the cap the delete's answer, then a FIN; an expiry
  likewise); scripted, with a stream client added to `ScriptedClient` (a partly taken answer means a reset; a delete
  with the client's end, and an allocated connection's end with a request's answer pending, both reset at the cap; a
  drain under the cap counts, refusing the source's next connection until its FIN).
- Fuzz: the cap oracle reads the server's current allocations, draining connections included (it read "ever
  allocated", which the defect passes); a close watch checks each source refusal and close against the address's open
  connections without an allocation. Seeds `tcp-source-release`, `tcp-source-drain`, `tcp-drain-bound`.
- Mutants, each failing: no recount (7 unit assertions and the cap oracle), no close (5, cap), a close under the cap
  (6, close watch), a reset for a FIN (3), no count in the drain (3, cap), a drain bound of a quarter (23, the drain
  oracle).
- Search (linux-clang-fuzz-search, 500 s a seed): seed 29 found a false red of the drain oracle, pre-existing since
  decision 11: a refused connection's reset in a slot freed that turn was read as the closed connection's. The close
  watch counts refusals per slot apart; the input joins the corpus. Final host and oracles:
  seeds 17 and 29, 198,562 and 203,943 executions, no finding.
- win-debug: `[turn-host]` on all three arms (32 cases), `[turn]`, `[socket-poller]`, `[stream-poller]`, `[udp]`, the
  corpus (33 inputs); win-clang-cl: `[turn-host]` and the corpus; clang-tidy 22.1.8 clean on the changed sources,
  clang-format changes no added line. linux-gcc-debug: `test_turn_host` (32 cases), `test_stream_poller`,
  `test_socket_poller`, `test_stream_socket`, `test_udp_ring` and `[turn]` pass without `[.netns]` (no root under WSL),
  as do the corpus and the `crd-no-|crd-check` guards but Sudan's; linux-gcc-release (LTO): no warning, `[turn-host]`
  and the corpus pass.

## Next

The first macOS run of the kqueue reference and the first macOS, Android and ARM compile of `socket_poller.cpp` and
the stream fixtures (dispatch a complete run once none of mine is queued or running), then the TURN client over a
stream, then TLS and DTLS. Also open: S/RES/2841 for the Sudan entry, and the unreproduced TSan red (row Remaining).
