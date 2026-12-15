# 2026-12-15: NET-REACH, stream connections from a base and a stream set in the loop's wait

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Contract: [S53, waited on by another loop](../design/network-foundation.md#stream-host),
[S83](../design/network-foundation.md#ice-host). Follows [the interim readings](2026-12-15-comply-interim-readings.md).

- **CI.** Complete run 49555658650 (00f46470d, still running): macos-x64-debug passed all 1992 cases, among them the
  kqueue fine-wait reference (f1285abaa), the rewritten wait-for-room cases (207adec66) and the TURN host's TCP and
  `TurnStream` cases, closing those two Remaining items. Every finished red is the Sudan entry (linux-clang-arm64-debug:
  `crd-repository-tools`, `crd-check-registers`, `crd-comply-sanctions-import`, `-imported` not run). Nothing dispatched.
- **Sudan.** S/RES/2841 (2026) still has no Digital Library record and ODS still answers with its error page.
- **Connect from a base.** `TcpSocket::connect`, `StreamPoller::connect` and `TurnStream::open` take the address a
  connection leaves from (RFC 8445 section 5.1.1.1); Linux's `IP_BIND_ADDRESS_NO_PORT` and Windows'
  `SO_REUSE_UNICASTPORT` leave the port to the connect. Another family is `FamilyMismatch`, an address the host lacks
  `AddressUnavailable`, an unspecified one the host's choice.
- **Stream set in the loop's wait.** `StreamPoller::wait_handle()`/`woken()` (S53): epoll's or kqueue's descriptor, the
  Windows completion port (AFD's polls armed first) or the poll set's event, which is taken and set again only when a
  look then saw what a wait reports. `MultiplexHandler::wait_handles()` gives up to `kMaxWaitAlso` (2) sources and
  `on_wake()` their bits; `SocketSet::wait_readable` reports each source by its bit, the one a Windows wait took
  included (`wait_events` now returns the index that ended it).

## Evidence

- New cases: `a TCP connection leaves from the host address it is given...` (127.0.0.2 on Linux and Windows, a second
  connection's own port, both refusals; with the bind skipped four checks fail) and `TcpPoller: its wait handle ends a
  loop's wait...` (nothing, a connection, taken, half read then the rest at once, all taken, the end, paused). The
  loop's wait case now runs two sources (the second alone ready: bit 2; a `kNoWaitHandle` keeps its place).
- Follow-up commit: the wait-handle case gained bytes that come while the loop sleeps, and the connect case an IPv6
  base (`::1`, and an IPv4 address for it). Under `CRD_NET_STREAM_QUEUE=0` three mutants each fail the case:
  `woken()` empty, `SocketSet`'s report of the event a Windows wait took dropped, and `wait_handle()` without its look.
  `crd-quic-board` (its own loop wait, now two sources) failed to compile on its unqualified `Span` after the first
  push; fixed, and it, `crd-quic-peer`, `crd-qmux-peer`, `crd-http2-peer`, `crd-stream-board` and
  `crd-fuzz-net-qmux-host` build on linux-gcc-public-checks (board and corpus run there and on win-debug).
- The poll set's first version failed the new case twice (a gained interest's note, then a new socket's unasked room),
  which made `wait_handle()` look before it sets the event; 20 repeats then passed.
- win-debug: `[poller],[io-loop],[ice-host],[tcp],[turn-stream],[qmux-host]` 180 cases pass, `[poller]` under
  `CRD_NET_STREAM_QUEUE=afd` and `=0` too. linux-gcc-debug: the same tags pass three times but the three namespace
  cases this host refuses (`unshare`); `crd-fuzz-net-turn-stream`'s corpus replays on both.

## Next

First macOS run of the two new cases: if kqueue's descriptor stays readable for a filter it requeued after a take,
the case's quiet waits fail there and `wait_handle()` needs a held zero-wait scan. `IceHost`'s stream half: its `TurnStream` slots on a `TcpPoller` (its handle second in `wait_handles`), `to_stream`
and `end_stream` into them, `on_stream_closed` after the turn, the relayed QUIC path's ChannelData through the
connection, the refusal lifted with it; since `IoLoop::wait` never asks `wait_handles` while UDP keeps the loop busy,
the host serves its stream set in turns that do not wait too (a bounded rule); the board for any per-datagram change.
Then TLS and DTLS.
