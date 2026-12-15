# 2026-12-15: NET-REACH, TURN's client over a stream

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S86 decision 7](../design/network-foundation.md#turn-client).
Follows [a connection counts against its source again](2026-12-15-net-reach-source-recount.md).

- **CI, one red from this track, fixed (207adec66).** Push run 49501507062 (0aad82b54) was macOS's first run of S87
  decision 9's three wait-for-room cases, and all three failed. In each, a slot filled until a wait reported nothing
  later regained room while the peer read nothing: macOS grows a send buffer as the peer acknowledges. And after the
  drain, a write beat the peer's reset to the socket. The cases now accept a wake only for room a write takes (the
  slot is then filled again; the end alone cannot write), and fill the slot again before the reset, so only the reset
  can wake it. Fixed buffers were tried first; on Linux they let the window open later, so they were dropped. Teeth:
  with AFD's end reported to writers, both poller cases fail.
- **Other CI reads.** The same run's linux-gcc-arm64-debug ran 5,098 tests and failed only the Sudan triple: the
  first ARM compile of `socket_poller.cpp` and the first ARM run of the TCP `[turn-host]` cases. The Android lane
  builds crd-crypto alone (`CRD_MODULES=crypto`), so no Android compile of crd-net exists, and that carried item is
  closed. Every red in 49399653981 is the Sudan entry, except macOS's fine-wait case, which predates f1285abaa.
  S/RES/2841 is still not in the UN library (its newest record is S/RES/2840). With 49399653981 running, I
  dispatched and cancelled nothing.
- **Landed (S86 decision 7):** `TurnClientConfig::stream` (RFC 8489 6.2.2, RFC 8656 12.5 and 15): no request goes
  twice (Ti, 39.5 s, is its whole wait), ChannelData is padded to four, nothing carries ECN, and the host hands in
  whole framed messages. `on_closed(socket)`, or a request unanswered for Ti (`error()` TimedOut; the host resets the
  connection), ends the allocation with the new `TurnEnd::Closed` and sends nothing, since the server ends it with the
  connection. A 5-tuple kept for a refused delete is freed, and `reset()` keeps the transport.

## Evidence

- Three `[turn-client]` cases over the test wire's stream mode, which faults any request sent twice, a write that is
  not one whole padded message, and ECN: padded ChannelData both ways, an hour of refreshes, a close ending both ends;
  Ti on a permission, the first Allocate and a made one, with no delete; a close while allocating or deleting, a kept
  5-tuple freed, another connection's close, UDP ignoring `on_closed`, `reset()` refusing a transport change.
- `crd-fuzz-net-turn-client`: control bit 0x20 runs streams (per-connection order, no loss or duplicates, the drop
  becomes a close), with oracles for each request once, whole padded writes, no ECN, nothing after a close until an
  Allocate, and a close ending the allocation Closed. Seeds `stream-channel-close` and `stream-ti`; no committed
  input sets 0x20. A 481 s search on linux-clang-fuzz-search: 948,863 executions, corpus 13 to 2,322, no artifact.
- Seven mutants each fail a case. Five also fail the corpus: retransmitting, no padding, a no-op close, Ti handled as
  over UDP, and ECN carried. The first channel seed missed the padding mutant (it delivered half a bind) until fixed.
- Lanes:
  - win-debug: all of `crd-net-tests` but `[.netns]` (1,587 pass, 10 skipped), and the TCP cases on all three arms.
  - win-clang-cl: `[turn]` and the TCP cases. clang-tidy 22.1.8 is clean, and clang-format changes no added line.
  - linux-gcc-debug: the TURN, ICE and TCP tags pass (three `[.netns]` cases need root), and the wait-for-room cases
    pass 8 runs out of 8.
  - linux-gcc-release (LTO): no warning.
  - Every lane passes the TURN corpora.
- No per-datagram path changed: `on_datagram` is untouched, and relayed data writes ChannelData in place, so no board
  run was needed.

## Next

The client host's stream connection: connect, frame with `turn_frame`, write whole padded messages with
backpressure, and reset on `Closed`. Over a stream server, `IceRelay` must never offer the TCP `mapped()` as a UDP
server-reflexive candidate, must not fall back to a Binding there on 486 or 508, and its in-place ChannelData writer
must pad. Then TLS and DTLS. Also open: S/RES/2841 for the Sudan entry, the unreproduced TSan red (row Remaining),
the first macOS run of the kqueue reference, and macOS's first run of the rewritten wait-for-room cases.
