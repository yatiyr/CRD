# 2026-12-14: NET-REACH, every ICMP error a relayed socket reads reaches the TURN client

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87](../design/network-foundation.md#turn-host) and the
[Linux socket's reports](../design/network-foundation.md#pmtu). Follows the [freed relay entries](2026-12-14-net-reach-freed-relay-entries.md).

- **CI:** nothing from this track. Every finished red of 49272743562 and 49299042127 is the register's Sudan entry.
  win-clang-cl compiled and passed crd-net-tests. win-tidy's names were fixed by 7b54fd549 after that run's commit.
- **Gap:** RFC 8656 section 11.5 relays ICMPv4 types 3 and 11 and ICMPv6 types 1 to 3. S87's host handed the
  server Packet Too Big alone, because the socket dropped every other report.
- **Landed:** with `UdpOptions::icmp_reports` (Linux), every ICMP or ICMPv6 error from a hop becomes a report carrying
  its type and code (`ReceivedDatagram::icmp_type`, `icmp_code`). The host's own reports (`SO_EE_ORIGIN_LOCAL`) and
  type 0 stay dropped: Linux passes an ICMPv6 error of unknown type up, and a type-0 slot would read as a datagram
  from the quoted peer, forgeable by anyone who names the port. `TurnServerHost` asks for this on relayed sockets
  only. Every other socket still sees Packet Too Big alone.
- **Linux router limit:** a router answers one source's refused datagrams with at most one error a second (`ip_error`,
  host-wide `route.error_cost`), and every ICMP error it sends that source drains the tokens. `RouterPath::pace`
  waits that second.

## Evidence (linux-gcc-debug in WSL; `[.netns]` under `unshare -Urn`)

- `[udp]` loopback: a closed port's 3/3 and 1/4, quoted whole. A datagram in a report's slot is no report. 80 paced
  reports are read 64 a call beside the datagram behind them. `[turn-host]` loopback: both reach the client, data 0.
- `[.netns]`, both families: the far host's closed port, the router's prohibited (3/13, 1/1) and unreachable (3/1,
  1/0) routes, and a loop's Time Exceeded (11/0, 3/0). An asking socket reads each, and a plain one reads nothing.
  The host's own oversized send is dropped. All four reach a TURN client. A forged ICMPv6 type 0 is dropped; type 1
  forged the same way arrives.
- `crd-fuzz-net-turn`: new oracle (DATA or ICMP; only section 11.5's types; data the MTU for Packet Too Big alone).
  New seed `icmp-errors` (`seed-2b5ec0aeffcc1dfe`).
- Eight mutants each fail a case or the corpus: origin, type 0, `every`, the slot's reset, the host's ask, every
  socket asking, the server's type filter and data rule (the last two only with the new seed).
- crd-net-tests passed 1,553 of 1,561 cases (8 skipped). `[.netns]` passed with and without `CRD_NET_UDP_RING=0`.
  All 40 rebuilt net fuzz corpora passed. Guards: only `crd-check-registers` (Sudan) is red. LLVM 22.1.8 tidy is
  clean on the six changed Windows-built sources. clang-format leaves the added lines unchanged.
- Loopback board (linux-gcc-release; MiB per CPU-second at both ends; best of 5 interleaved; HEAD/a1a02cdf5): plain
  858/847 and 871/850, guarded 833/851 and 852/844 (1 MiB windows); fixed 64 KiB 500/499 and 511/506, guarded 494/498
  and 505/491; TURN relayed 793/786, 821/806, 405/405, 403/389. No row is 2% down in both runs.

## Next

CI audit: 49370813573 and 49370794143 (a1a02cdf5), 49356378314, 49345283747, and this batch's run. Then NET-REACH's
Remaining items in row order: the server host over an injected `DatagramPoller` with its host fuzz target, then the
`settle` test seam.
