# 2026-12-13: NET-REACH, TURN's server on the host's sockets

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 15. Contract: [S87](../design/network-foundation.md#turn-host).
Follows [TURN's client](2026-12-13-net-reach-turn-client.md).

**CI first.** Nothing from this track. In 49011768636 (fba33a366) every finished red job fails only the register
tests, but win-tidy, whose two findings (`io_loop.cpp:510`, `fuzz_host_watch.cpp:123`) are fixed at HEAD (1f401a2bd).
S/RES/2841 (2026) is still unpublished (ODS answers its symbol with HTML, 2840's with a PDF), so the register guard
stays red by design. 49032844949 (c167da76f) is pending; asan, tsan, win-asan and arm64-asan of 49011768636 still run.

## What landed

- `ReadySet` (ready_set.hpp, private): the stream host's readiness, moved out of `TcpPoller` into one owner of
  level-triggered readiness over numbered tokens; `TcpPoller` now holds its slots over it.
- `DatagramPoller` and `UdpPoller` (udp_poller.hpp): many UDP sockets on one thread at the cost of what is readable.
- `TurnServerHost` (turn_host.hpp): S85's server behind listener and relayed sockets of one `UdpPoller`, ports drawn
  as RFC 6056's Algorithm 2 draws them, EVEN-PORT and its pair, DF per Send (section 14), Packet Too Big to `on_icmp`.
  A walk on from one draw (Algorithm 1) failed an Allocate in about one run in three here: Windows keeps 15 blocks of
  100 ports between 50000 and 61910 from applications, and 64 steps from a draw inside one met nothing else.
- `UdpSocket::forbid_fragments`: a socket switches between DF and fragmentation after it opens.
- `TurnServer::on_send`: DONT-FRAGMENT sets DF in IPv4-to-IPv4 relaying alone (section 13, read today).
- `turn_fixture.hpp`: the long-term users `test_turn.cpp` kept, shared with the host's cases.

## Evidence

- win-debug: every `[net]` case passes (1246, 8 skipped); `[udp-poller]`, `[turn-host]` and the stream cases in each
  ready-set arm (best, `CRD_NET_STREAM_QUEUE=afd`, `=0`). One run of the poll-set arm met a reset in two
  `test_stream_socket.cpp` cases, which use no poller; three reruns of that arm and of the file passed.
- linux-gcc-debug: every `[net]` case outside a namespace passes (1248, 8 skipped), every `[.netns]` case under
  `unshare -Urn` (18), among them the new one: 1400 bytes cross a 1280-byte hop fragmented without DONT-FRAGMENT, and
  with it the router's Fragmentation Needed reaches the client as ICMP 3/4, MTU 1280. Guards (`crd-check*`, `crd-no-*`,
  every `crd-fuzz-net-*` corpus, `crd-net-udp-recvmmsg`): all pass but `crd-check-registers` (Sudan, above);
  `crd-check-allocation-results` first caught the host's poller checked eight lines after its construction, fixed.
- linux-clang-tsan: the same 67 cases pass. Both Windows ready-set CTest arms pass five times over.
- Strict clang-tidy (LLVM 22, `tidy-files.py`) on all 16 changed C++ files: clean once two test constants took local
  names.
- `crd-fuzz-net-turn` with a new oracle (DF to IPv4 peers alone): 292,282 executions in 400 s, no finding;
  `crd-fuzz-net-turn-client`: 244,647, no finding. The oracle has no teeth yet: 200,235 executions of the server
  without section 13's rule never reached a Send to an IPv6 peer (a seed for it is Remaining).
- Mutations, one per rule (11): a draw not random, odd even ports, the pair not bound, a held port not drawn again,
  no DF switch, a relay not closed, section 13's DF, the netns pair (a relay never fragmenting, the MTU without its
  headers) each fail a case. Two survive by design: the poll set's note cleared by a receive saves a look, never a
  report; a port the host refuses (`Permission`, Windows' excluded ranges) has no host here to show it.
- No per-datagram path of the I/O loop or the QUIC host changed, so no loopback board was owed; the relay's own
  board is the next slice's.

## Next

The host over an injected `DatagramPoller` with a host fuzz target (Busy and refused sends, truncation, receive
errors, no free slot, the refused-port redraw) and the `crd-fuzz-net-turn` seed for an IPv6 Send; TURN's relay board
on loopback (also the QMux host's `TcpPoller::wait`, which gained one indirection, against c167da76f); every ICMP
error from relayed sockets (`read_report` keeps all but Packet Too Big from receive, a hot-path change the board
measures); TURN's client host and relayed candidates into ICE.
