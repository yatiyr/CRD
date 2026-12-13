# 2026-12-13: NET-REACH, the relay's routes guarded

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92 decision 6](../design/network-foundation.md#relayed-quic).

CI: nothing from this track. Every failed job of 49102671745 and 49086521773 fails only the register's Sudan entry
(`crd-check-registers`, the sanctions import tests, `crd-repository-tools`) or TP-5; S/RES/2841 (2026) is still not in
the UN Official Document System. Complete run 49115212829 was dispatched on fbf7c8802.

## What landed

1. **Security: a relay sends to no peer no live session asked for (2abe020f1).** The in-place path asked the TURN
   client for a channel, which stays bound at the server for ten minutes after its user leaves, and kept a hint found
   before the leave. Now `IceRelay::channel` names only a channel a joined user's completion selected (that exact
   peer, the socket of its family), `IceRelay::leave` changes `routes()`, and `IceHost::wrap` sends a Send indication
   only toward a pair a live session carries. The hinted branch is untouched.
2. **No delete beside an unanswered Allocate (fbf7c8802).** `TurnClient::release` kept no Allocate on the wire, so its
   delete could overtake it and leave a stale allocation. The Allocate now keeps its transaction; its success is
   deleted when it comes, and a challenge, an error or its timeout ends the release with nothing to delete (S91
   decision 4). The host oracle's "overtaken" excuse is removed (the replayed one stays).
3. **Back-pressure on a relayed connection.** A QUIC client case over a TURN stand-in (ChannelData both ways through
   socket 1): socket 1 stuck under bulk data queues 6 and holds, nothing goes into socket 0's room, the echo completes
   once it drains. This kills S92's surviving mutation, which drops 8 then 12 datagrams.

## Evidence

- **Teeth, item 1.** The host case has two sessions on one allocation, one removed, no consent guard. On 0e8350127's
  rules 3 cases fail. Each rule alone: the routes change (2), the selection (2), the carried pair (2), the family (1).
- **Teeth, item 2.** `[turn-client]` fails 8 checks on the old client. Seed 9c63d973 fails the new host oracle ("no
  delete before the latest Allocate's success") and, with that oracle off, the 437 oracle. Both pass with the fix.
- **Fuzz oracles.** `crd-fuzz-net-ice-relay` checks every channel it names against the users' selections; seed
  `leaver-channel-no-route` fails without the rule. `crd-fuzz-net-turn-client` lets an Allocate be resent only while
  a release waits for it, and refuses a delete before the success. Its first run found the old oracle's "Allocate only
  while allocating" against the new rule. Finding 79b7b830 is kept in its corpus and fails the old client.
- **Fuzz runs**, linux-clang-fuzz, 300 s at 2 jobs: ice-host 15,489, ice-relay 367,142, turn-client 522,504
  executions, no finding. The ice-host, ice-relay, turn-client, turn and stun corpora replay clean.
- **Builds and suites.** linux-gcc-debug whole `[net]`: 1,293 of 1,307 pass, 9 skip; the 5 failures are the root-only
  namespace and netlink cases. linux-gcc-release (LTO) builds crd-net-tests and the three fuzz targets with no warning.
  LLVM 22 tidy is clean on all 10 changed C++ files.
- **No board run owed.** No per-datagram path changed: wrap's hinted branch, the loop and the QUIC host's send are
  untouched.
- **Residual, by design.** The relay's own permission table is per address and keeps a leaver's address while another
  session checks (S89). Connection data no longer rests on it.
