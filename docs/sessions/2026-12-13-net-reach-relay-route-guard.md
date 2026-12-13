# 2026-12-13: NET-REACH, the relay's routes guarded

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92 decision 6](../design/network-foundation.md#relayed-quic).

CI: nothing from this track. Every finished red job of complete run 49102671745 (015e62bdd) fails only
`crd-check-registers`, `crd-comply-sanctions-import` and `crd-repository-tools` on the register's Sudan entry;
S/RES/2841 (2026) is still not in the UN Official Document System (its symbol returns HTML, 2840 a PDF).

## 1. A relay sends to no peer no live session asked for (security)

The in-place path (6a3d868c7) took `IceRelay::channel`, which asked the TURN client alone: a channel a user that left
selected stays bound at the server for ten minutes, so a removed session's peer kept receiving a connection's
ChannelData, from a hint found before (the leave did not change `routes()`) or found afresh. Its Send-indication
fallback passed `IceRelay::send`'s check, which is per address and keeps a leaver's permission while any other session
checks. Fixed at the cause:

- `IceRelay::channel` names a channel only when a joined user's completion selected that exact peer on that relayed
  socket's family; `IceRelay::leave` changes `routes()`.
- `IceHost::wrap` sends a Send indication only toward a pair a session still using the relay carries.
- The hinted branch is untouched (no per-datagram cost; the board's rows are direct paths, which never call `wrap`).

Proof (linux-gcc-debug): a new `[ice-host]` case, two sessions on A's one allocation toward B's two addresses, no
consent guard, session 0 removed before session 1 settled and again after: its peer is Dropped from the old hint and
a fresh one, the server still holding its channel, and nothing reaches that address for 7 s while session 1's
consent goes on. `[ice-relay]`: the leaver's channel is no route at the relay; a dual allocation's IPv4 socket names
no channel to the IPv6 peer selected on its sibling. The existing relayed-socket case now sends its Send indication
before the bind; another port of B's address is Dropped (no pair carries it). Teeth, each alone: no `routes()` change
on leave (2 cases fail), the channel ignoring selection (2), no carried check (2), no family check (1); all three
rules reverted, 0e8350127's code, fails 3 cases. `crd-fuzz-net-ice-relay` gained the oracle "a channel is a route only
while a joined user selected it" and the seed `leaver-channel-no-route`, which fails the oracle with the selection
rule removed and passes with it.

## 2. No delete beside an unanswered Allocate (client)

0e8350127 taught the host fuzz oracle to excuse a 437 when A's delete overtook its own Allocate on the wire. The cause
was the client: `TurnClient::release` abandoned an Allocate on the wire and sent the delete at once. Now the Allocate
keeps its transaction and retransmissions; its success is deleted when it comes, and a challenge, another error or its
timeout ends the release with nothing to delete (S91 decision 4 rewritten). The oracle's "overtaken" excuse is gone
(the replayed one stays) and a new one fails any delete A sends from a socket whose latest Allocate has not had its
success delivered. Kept seed 9c63d973: fails the new oracle on HEAD's client, and with that oracle off fails the 437
oracle; passes with the fix. A first cut also refused the delete's own 438 retry; `test_turn` and `test_ice` caught it.
Cases: `[turn-client]` success after the release (deleted at 40 ms, none before), a challenge (no retry, no delete),
no answer (retransmitted, Busy to a new Allocate, ended at the timeout); 8 checks fail on HEAD's client.

## 3. A relayed connection under back-pressure

S92's surviving mutation (no hold of a relayed socket while the set's socket under it is held) is not equivalent with
two set sockets: the connection then writes into the free socket's room and the push to the held one drops it. New
case over the virtual network with a TURN stand-in (`TurnStandIn`, ChannelData both ways through socket 1): socket 1
stuck under bulk data queues 6 and holds, nothing reaches socket 0, and the echo completes once it drains. The
mutation fails it (8 then 12 datagrams dropped).

## Evidence

linux-gcc-debug: `[turn]`, `[relayed-quic]`, `[ice-relay]`, `[ice-host]`, `[ice]` and `[client-migration]` pass but
the namespace cases that cannot configure here. The whole `[net]` run: 1,293 of 1,307 pass, 9 skip, and the 5 failures
are the root-only namespace and netlink cases ("Operation not permitted"), none touched. linux-clang-fuzz:
`crd-fuzz-net-ice-relay` 300 s at 2 jobs, 371,134 executions, no finding; the net fuzz corpora replay clean. LLVM 22
tidy is clean on all 9 changed C++ files; the Allman check passes. No per-datagram path changed (wrap's hinted branch,
the loop and the QUIC host's send are untouched), so no board run was owed.
