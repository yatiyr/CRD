# 2026-12-15: NET-REACH, ICE's relay over stream servers

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89 decision 8](../design/network-foundation.md#ice-relay).
Follows [the connection under a stream client](2026-12-15-net-reach-turn-stream.md).

- **CI.** Nothing new from this track. Every red that finished since the last read (49501507062 on 0aad82b54,
  49399653981 on 6e8498e9f) is the register's Sudan entry (`crd-check-registers`, `crd-comply-sanctions-import`,
  `crd-repository-tools`' UN embargo case), plus linux-gcc-shipping's LTO `-Wstringop-overflow` in
  `fuzz_turn_host.cpp:508`, which 53cde7050 already removed. No complete run of this track was queued or running, so
  complete run 49555658650 was dispatched on GitHub's main (00f46470d): the first hosted compile of `turn_stream.cpp`.
- **Landed (S89 decision 8).** `IceRelay` takes `TurnClientConfig::stream` servers: one connection per allocation
  from its base (`IceRelayOutput::to_stream` under the entry's number, `on_stream` for each whole message); a UDP
  datagram from the server's address is never the stream allocation's, and `allocated_on` names none. The client
  going idle ends the connection (`end_stream`: a reset after Ti, a FIN otherwise); the host's report of an end
  (`on_stream_closed`) ends the allocation with nothing told back; a lost or closed base resets its connection and
  its return allocates anew on a new connection, never resuming by a refresh. A connection the relay ends clears the
  client's kept 5-tuple (a refused delete keeps one over UDP), so the next allocation is not refused as `SameTuple`
  on what is a new connection. A stream allocation's mapped address is
  no server-reflexive candidate, and 486 or 508 asks for no Binding. `IceHost` refuses a stream server until it
  carries the connections (row Remaining).

## Evidence

- `test_ice.cpp` `[ice-relay]`, two cases against S85's server over a pump whose stream entries are connections
  (whole padded messages, a new 5-tuple per connection, nothing carried once either end closed): candidates,
  data both ways through the channel, no retransmission, no UDP datagram, a UDP datagram from the server Ignored, the
  host's cut, a joining session's new connection; 486 over UDP (one Binding) against a stream (none, a FIN); Ti's
  reset with the request sent once, then a rejoin; the release's FIN, also with the delete refused (403), each then
  a rejoin on a new connection; a lost base's reset and its return on a new connection.
  `test_ice_host.cpp`: a stream server leaves the host not ready.
- Ten mutants (reset never, reset always, the reflexive candidate kept, the Binding kept, UDP taking the stream
  entry, a lost base keeping its connection, the host's own report answered, `allocated_on` naming a stream, every
  message over UDP, the kept 5-tuple left): each fails a case; the corpus alone kills three.
- `crd-fuzz-net-ice-relay`: a stream arm (control bit 8; ops 11 and 12 deliver a connection's messages in order, cut
  it, or carry a hostile server's bytes) with oracles: each entry's connection from one base to one server, no
  request twice, nothing for a UDP server on a stream or the reverse, each connection opening with an Allocate, a
  reset whenever a base is lost or closed and no connection left from one, a stream server's address taking no UDP
  datagram, no end while the host reports one. Three seeds; the busy-loop seed's control byte 0xFF became 0xF7 to keep its meaning.
- Lanes: win-debug (`[ice]`, `[ice-host]`, `[ice-relay]`, `[turn]`, `[stun]`: 206 cases), win-clang-cl, clang-tidy
  22.1.8 clean on the five sources, linux-gcc-debug (the same tags; three namespace cases need `unshare`, which this
  host refuses unprivileged), linux-gcc-release LTO with no warning. Search on linux-clang-fuzz-search
  (`crd-fuzz-net-ice-relay-libfuzzer`, seed 1215): 523,554 executions in 421 s, corpus 20 to 2,017, no finding
  (before the last three oracles and the kept 5-tuple fix).
- Board (the relay's receive now goes through `take()`; linux-gcc-release, `quic_board.py --workload bytes --guarded
  1 --relay-paths --turn --baseline-turn --baseline-guarded`, best of 5 interleaved rounds, ends and relay MiB per
  CPU-second, b1a1bc1d7 against a41d4717b in two runs with the programs swapped), HEAD/parent:

  | arm | 1 MiB run 1 | 1 MiB run 2 | fixed 64 KiB run 1 | fixed 64 KiB run 2 |
  |---|---|---|---|---|
  | relayed | 644/628 | 654/636 | 607/612 | 607/616 |
  | relayed without trains | 492/487 | 482/485 | 472/478 | 478/467 |
  | relayed without DF | 574/578 | 579/569 | 546/547 | 550/549 |
  | allocated (direct) | 848/833 | 855/844 | 811/817 | 807/810 |
  | server relays | 629/624 | 641/634 | 604/608 | 614/615 |

  No arm costs more than 2% in both runs (relayed fixed: 0.8% and 1.5%); none dropped a datagram.

## Next

`IceHost`'s half (row Remaining): the stream slots in the loop's wait, connections bound to their base, the relayed
QUIC path's ChannelData through the connection, the refusal lifted. Then TLS and DTLS. Still open: S/RES/2841 for the
Sudan entry, the unreproduced TSan red, macOS's first runs of the kqueue reference and the wait-for-room cases, and
49555658650's first hosted runs of `turn_stream.cpp`.
