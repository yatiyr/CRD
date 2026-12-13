# 2026-12-13: NET-REACH, QUIC on a relayed pair

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic).

CI: nothing from this track. Every failed job of 49073880985 and 49086521773 fails only the register's Sudan entry
(and the tests reading it) or TP-5. Both runs passed the TickClock re-anchor wait on linux-gcc-arm64-debug: the
hosted proof of ac8a2a67d, so that item is closed. Complete run 49102671745 was dispatched on 015e62bdd.

## What landed

- Relayed sockets (`kFirstRelayedSocket` on): `IceHost::socket_of()` names one for a relayed base; its route and its
  consent belong to the relayed pair, never to the set's socket under it.
- Receiving: a peer's QUIC in channel data or a Data indication is unwrapped in place (`RelayedDatagram`) and
  admitted from the relayed socket after a bounds check; stateless answers go back through the relay, or are dropped.
- Sending: a relayed connection writes behind 4 bytes of room and `PathRelay::wrap` writes ChannelData's header
  there; a Send indication of the relay's until the channel is bound; `RelayHint` caches the route per connection.
- Sizes: `max_udp_payload_size` and the largest datagram 4 bytes lower, both legs' base and no PMTU probe: ChannelData
  carries no DF, so a server may fragment it past itself (RFC 8656 section 13 read; a review found the first gate on
  DONT-FRAGMENT wrong and it was removed). `turn_wrap_channel_data` wraps in place.
- `IoLoopCounters::stun_cut` counts STUN cut short apart from foreign protocols: before the bind a peer's probe near
  the advertised size arrives as a Data indication too long for the slot (S92 decision 5; Linux's run caught it).

## Evidence

- win-debug: `crd-net-tests [net]` 1,286 of 1,296 pass (10 skips). linux-gcc-debug: the affected tags pass three
  runs in a row; the whole `[net]` run's only failures are five namespace and netlink cases that cannot configure
  their namespace here ("ip link: Operation not permitted"), none touched. linux-gcc-release (LTO) builds the net
  tests, the board and six fuzz targets with no warning. LLVM 22 tidy is clean on every changed source.
- New cases: over real loopback sockets through `TurnServerHost`, a relay-only client, a relay-only server and a
  client whose server took DONT-FRAGMENT echo QUIC guarded by consent both ways; the IceHost relayed socket (route, consent,
  wrap, hint, routes bump at the bind, all gone with the allocation); loop admission and answers through the relay;
  the SendQueue offset; ChannelData wrapped in place.
- Mutations: 17, one per rule; 16 fail a case. The survivor is the relayed socket held with its set socket (Remaining).
- Fuzz, linux-clang-fuzz, 300 s at 2 jobs each: `crd-fuzz-net-ice-relay` 85,669 and `crd-fuzz-net-turn-client`
  133,460 executions, no finding. `crd-fuzz-net-ice-host` found a 437 to a fresh Allocate, which also reproduces at
  015e62bdd: A released an allocation while its Allocate was in flight, and the delete overtook that Allocate on the
  wire, so the server made an allocation A never asked for (the stale case of S91 decision 4). The oracle now dates
  every wire datagram and excuses such an Allocate. The input is a corpus seed. Then 600 s more at 2 jobs: 21,446
  executions, no finding.

## Board

`quic_board.py --guarded 64 --baseline-guarded --workload bytes`, linux-gcc-release, s92 against 015e62bdd, both
ends' MiB per CPU-second, best of five interleaved rounds; run 2 swapped the programs. Every row within 2%.

| row | run 1 s92 / base | run 2 s92 / base |
|---|---|---|
| 1 MiB, unguarded | 879 / 877 | 859 / 864 |
| 1 MiB, guarded by 64 sessions | 888 / 876 | 854 / 864 |
| fixed 64 KiB, unguarded | 519 / 489 | 529 / 527 |
| fixed 64 KiB, guarded | 507 / 498 | 522 / 516 |
