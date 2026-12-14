# 2026-12-14: NET-REACH, a router's real Packet Too Big on a relaying client's leg, and NET-TUNE.16

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic).

## CI

Every failed job of 49181019986 (27) and 49200743697 (7) was read. Each fails only on the register's Sudan entry
(`crd-check-registers`, `crd-comply-sanctions-import`, `test_the_un_embargo_is_written_from_the_resolutions`), one also on
TP-5. None has a compile or link error. 49220329508 and the push run for 18a5234d6 are still queued.

## What landed

- **NET-TUNE.16** (operator rule: NET-REACH is a reachability row, not a speed row): the relayed path's throughput, the
  relay's datagrams per receive, `IceHost::base_of` and `crd-fuzz-net-ice-host`'s rate, with their numbers and leads.
  The board's TURN arms had already closed the `rebind()` item.
- **Exact room:** `TurnClient::indication_room(family, bytes)` gives the largest datagram whose Send indication carrying
  DONT-FRAGMENT fits. It accounts for the allocation's peer family, FINGERPRINT and DATA's padding.
  `IceHost::relayed_too_big` uses it in place of the IPv6 worst case of 63 bytes, which put every IPv4 report from a
  1280-byte hop under QUIC's floor.
- **IPv6 leg base:** a relayed path searching through an IPv6 server leg now starts from QUIC's floor
  (`QuicHost::limit`, with a static_assert). Its 1228-byte base probe could never fit a 1280-byte leg as an indication.
- **Real kernel case** (`[.netns]`): the client is on the near host, and S85's server and QUIC's server are on the far
  host, with a 1280-byte hop between. It has four arms (leg and peer families, with and without DONT-FRAGMENT). The
  relayed real-socket cases now share one fixture, `RelayedWorld`; `RouterPath::inside` runs the TURN host in the far
  namespace.

## Evidence (linux-gcc-debug in WSL; the `[.netns]` cases under `unshare -Urn`)

- **IPv4 leg:** the first report sets the limit, and the next probe proves it with no further report. That is 1212
  toward an IPv4 peer and 1200 toward an IPv6 one. QUIC refuses no report and finds no black hole.
- **IPv6:** every report (24) is under the floor and ignored. The search completes at 1200 with no black hole.
  - On HEAD's base, the same run ended in state Error at 1200 after 3 probes.
  - QUIC refused one report, which quotes a long-header packet (logged: first byte 0xc5). That is the client's Initial,
    sent as a Send indication before the channel bound, as S92 decision 1 accepts. The case checks that no report is
    refused once ChannelData carries the connection.
  - Without DONT-FRAGMENT nothing is probed. The base is 1228 (ChannelData fills the leg's 1232), and no report quotes
    a datagram of the connection's.
- **Mutants**, each killed:
  - the worst-case limit fails the IPv4 arm (0 hints; it reached 1212 by loss alone) and the `[ice-host]` unit case;
  - a limit that ignores the peer's family fails the IPv6-peer arm (12 reports ignored);
  - no rounding down to 4 fails the TURN and `[ice-host]` unit cases;
  - HEAD's IPv6 base fails the IPv6 arm. That proof runs only under the namespace (Linux CI's
    `crd-net-router-namespace`): the simulated stand-in's peers are IPv4, whose own base is already the floor.
- **Runs:** `[.netns]` passed 21 of 21 cases in three runs, and again with `CRD_NET_UDP_RING=0`, as did
  `crd-net-udp-recvmmsg`'s filter. The `crd-check-*` and `crd-no-*` guards pass, except the register's red. The
  `[turn]`, `[ice-host]`, `[ice-relay]`, `[relayed-quic]`, `[stun]`, `[client-migration]`, `[quic-pmtu]`, `[io-loop]`
  and `[quic-client]` tags pass, except two `[.netns]` host-watch cases, which need the namespace.
- **New unit case:** `indication_room` is checked against the bytes the client writes, for both families, with and
  without FINGERPRINT, at sizes 1196 to 1207.
- **Fuzz:** `crd-fuzz-net-ice-host` (exact-room and padding oracle) replays its 16 inputs, and libFuzzer ran 300 s on
  `linux-clang-fuzz-search` (11,424 executions, seed 487) with no finding.
- **No board run:** only the report path and path start changed, so no per-datagram code moved.

## Next

1. CI: read 49220329508 and the first run that covers this commit.
2. NET-REACH in row order: a move onto a relayed path whose server took DONT-FRAGMENT, which then searches; then the
   server's refusal through the relay and a relayed socket's close.
