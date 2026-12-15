# 2026-12-15: NET-REACH, a stream TURN server's connections on the ICE host

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91 decision 7](../design/network-foundation.md#ice-turn-host).
Follows [the Sudan interim reading](2026-12-15-comply-sudan-2841-interim.md).

- **CI.** Complete run 49555658650 (00f46470d, 15 jobs still running): all 15 failed jobs fail only on the Sudan entry
  (`crd-repository-tools`, `crd-check-registers`, `crd-comply-sanctions-import`, both repository checks), which
  0444d0c21 fixed. Nothing dispatched while it runs.
- **Landed (S91 decision 7).** `IceHostConfig::streams` carries a `TurnStream` per relay entry. `to_stream` connects
  from the base, and `end_stream` closes. An end under the relay is told at the end of the turn's reading, and nothing
  the relay sends to that entry before then opens a new connection.
- **Receiving and sending.**
  - `MultiplexHandler::next_streamed` hands a peer's QUIC to the loop in place, in the connection's buffer
    (`TurnStream::next` is now writable). The loop asks for it after the sockets and before the timers, within the
    turn's budget.
  - `RelayRoute::stream` makes `wrap` send ChannelData through the connection: `Sent`, never the datagram socket,
    which no longer holds the path back while another socket of the set has room. With every socket held (a
    one-socket host whose datagram socket backed up), `QuicHost::serve` finds no room: that stall is open.
  - The full-connection rule: a datagram the connection has no room for is dropped whole.
  - A datagram socket's Packet Too Big report never names a stream route.

## Evidence

- `test_ice_host.cpp` (`[turn-stream]`, over pipes to S85's server):
  - Completion behind a firewall, with 40 s of consent as ChannelData both ways through one connection from the base,
    and none over UDP. The delete goes through it, then a FIN, nothing told back, and the wait handles drop.
  - The server's FIN or reset fails the selected pair at that turn.
  - A refused connect is told once and never retried while nobody waits, then the next session gets a new connection.
  - `wrap` sends over the stream, through the found route and through the hint, padded; a full connection takes
    exactly (65536 - 8 x 3008) / 1204 = 34 datagrams and then drops; a failed write is told at the next turn, which
    comes at once, with no reconnect even for a removed session's delete.
  - A report naming the stream route is refused.
- `test_quic_client.cpp`:
  - A QUIC echo over real TCP through `TurnServerHost`, both roles. Every relayed datagram goes through the
    connection (`streamed` == `relayed_quic`, no channel data on UDP), guarded, then removed.
  - The stand-in's stream route writes while its datagram socket is held (another socket has room).
  - The relaying loop sleeps in `IoLoop::wait` with a silent datagram socket. Its server's write on the connection ends
    the wait within 50 ms (the loop's own limit is 100 ms), and an idle second takes fewer than 400 turns. This passes
    on all three Windows stream sets.
- Mutants: 13, each killed (sent over UDP on the fast or slow path, the too-big skip, the hold-back skip, reopening
  a closed connection, `end_stream` keeping it live, never telling, dropping QUIC, no turn at once after an end, no
  serve, no stream handle, no busy turn, an unspecified source). The live check in `stream_out` was equivalent, and
  that check is gone. Dropping `woken()` from `on_wake` survives on all three Windows sets, because
  `wait_handle()`'s own look already marks the socket; the call stays, as `StreamPoller`'s contract asks.
- Lanes:
  - win-debug: `[ice-host],[ice-relay],[io-loop],[turn-stream],[relayed-quic],[quic-client],[turn-host],[ice],[turn],[poller],[tcp]`,
    348 cases.
  - win-clang-cl builds, and win-tidy is clean.
  - linux-gcc-debug: the same tags pass, and the three kernel-notice cases pass under `unshare -Urn`. The corpora of
    `crd-fuzz-net-turn-stream`, `-ice-host` and `-ice-relay` replay clean.
  - linux-gcc-release: `crd-net-tests`, `crd-fuzz-net-turn-stream` and `crd-quic-board` link under LTO with no
    warning.
  - win-debug: the 20 `crd-check*` and `crd-no-*` guards pass, `crd-check-include-budget` among them.
- Board (linux-gcc-release, `--guarded 1 --relay-paths --turn --baseline-turn --baseline-guarded --baseline-plain`, 5
  rounds, HEAD/0444d0c21 in two runs, programs swapped). No row costs over 2% in both runs.
  - 1 MiB: plain +0.9/-1.3%, guarded +0.9/+1.1%, relayed -1.1/-1.1%, server relays -0.4/+3.5%, allocated -1.4/0%.
  - Fixed 64 KiB: plain -0.4/-1.2%, guarded -0.7/0%, relayed -0.5/0%, without trains -1.4/-0.6%.

## Next

- CI first:
  - When 49555658650 ends, audit its TSan, ASan, LTO and Windows jobs for `turn_stream.cpp`.
  - With none of this track's runs live, dispatch a complete run on this head. It confirms the Sudan fix and gives
    macOS its first run of 56386a8be's wait-handle and connect cases and of this batch's stream cases on kqueue.
- `crd-fuzz-net-ice-host` gains a stream server arm with its oracles.
- A stream route written while every datagram socket is held.
- Then TLS and DTLS for TURN.
