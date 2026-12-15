# 2026-12-15: NET-REACH, a client's end drains what it is owed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 10](../design/network-foundation.md#turn-host).
Follows [no host spins on a connection's end](2026-12-15-net-reach-stream-no-spin.md).

- **CI:** nothing from this track. Every newly finished red (49370813573, 49361704803, 49356378314) fails only on
  the Sudan register entry. Neither run's commit contains 55d374698, so no hosted run has compiled `socket_poller.cpp`
  yet. My queued 49399653981 is pinned to 6e8498e9f, before it, so it never will; I dispatched nothing while it is
  queued.
- **Defect:** S87 decision 8 reset a connection at the client's end whenever its socket had not yet taken all it
  held. A client that half-closes after its last request lost the answers in flight.
- **Fix (decision 10):** from the end's read, a connection has `stream_drain_ns` (10 s) to hand on its whole requests
  and have every answer taken, asking for room alone. It gets a FIN the moment the last byte leaves (in the turn's
  writes, as room comes, or at the turn's end), and a reset at the bound however little left. Once no whole message
  waits, its allocation ends and the message the end cut is dropped. The setup bound still runs. Progress never
  extends the bound.
- **Fuzz harness fix:** the first search found that the oracle "a live allocation's relayed socket is open" assumed
  only a closed connection ends a client's allocation. It now also allows it once the server read the client's end.
  The input is in the corpus as `60901de2`. In its place, a new oracle: a closed connection's allocation has ended. A
  later search reset the second client's connection after its end. That client writes its own messages, bypassing the
  `clean` tracking, so the reset oracle now covers strangers' request-only connections (as `answerable` does); its
  input is `c3c052a9`. The GCC LTO release lane then flagged the target's byte loops (`-Wstringop-overflow`, a
  vectorised false positive). They now copy through `Reader::take`.

## Evidence

- New cases: scripted, five variants (1 or 200 requests, no room or 12 bytes, room before the bound or never). The
  connection stays open with room asked for alone past the frame bound and up to the bound less 1 ns. Room then
  brings every answer and a FIN; otherwise the bound brings a reset with nothing whole sent. Room that comes after
  the turn's reports drains at the turn's end. Over real loopback sockets (`HoldingPoller`), a client allocates, sends
  two Binding requests, a Send and `shutdown_send` while writes are held. The Send reaches its peer (the relay's close
  flushes what was staged for it) and the allocation is gone at once. Released, it reads
  both answers and a FIN; held past the bound, it reads a reset. `stream_drain_ns = 0` is refused.
- HEAD's behaviour (mutant M1) fails both new cases and the corpus. Five more mutants fail a case: no expiry, no
  scheduled bound (both also fail the corpus), no FIN at the turn's end, the allocation kept (it fails the corpus too,
  through the new oracle), and the cut message kept. That last one cannot reach the fuzz oracle, because a cut request
  makes a connection unclean.
- win-debug and win-clang-cl: `[#test_turn_host]` passes on all three arms (best, `afd`, `0`; 28 cases). The corpus
  (28 inputs with the new seed `tcp-drain-fin-or-reset`, `60901de2` and `c3c052a9`) passes. linux-gcc-debug:
  `[turn-host]`, `[socket-poller]`, `[stream-poller]` and `[turn]` pass (71 cases), as does the corpus. The
  `crd-no-|crd-check` guards pass except Sudan's. linux-gcc-release (LTO) builds both targets with no warning;
  `[turn-host]` and the corpus pass.
- Fuzz oracles: a connection of whole requests is reset after its end only at the drain or setup bound, and none
  outlives the drain bound; a closed connection's allocation has ended. Final runs on the final harness
  (linux-clang-fuzz-search, 500 s each), seeds 17 and 29: 220,637 and 215,171 executions, no finding.
- clang-tidy (LLVM 22.1.8) is clean on the three changed sources. clang-format changes no added line. Decision 10 adds
  no per-datagram path, so there is no board.

## Next

The first macOS (kqueue) run of decision 9's cases. Then T13's bound on connections per source, the client over a
stream, then TLS and DTLS.
