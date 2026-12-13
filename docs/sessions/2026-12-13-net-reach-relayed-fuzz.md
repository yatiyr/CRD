# 2026-12-13: NET-REACH, the host fuzz target through the relay

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92 decision 6](../design/network-foundation.md#relayed-quic).

CI: nothing from this track. All 16 failed jobs of 49102671745 fail only the register's Sudan entry
(`crd-check-registers`, `crd-comply-sanctions-import`, `crd-repository-tools`; Repository checks on the same entry);
S/RES/2841 (2026) is still not in ODS (HTML for it, a PDF for 2840). 49115212829 (fbf7c8802) and 49118033871 have not
started.

## What landed

`crd-fuzz-net-ice-host` now reaches the relayed path, which the row's Remaining named as owed (test-only):

- **Through the relay.** An operation blocks or unblocks the direct path between the hosts (the wire drops what each
  sends to the other's host addresses), so sessions complete over A's relayed candidates: Allocate, permissions,
  checks as Send and Data indications, nomination, ChannelBind and consent as ChannelData. B has two sockets, its odd
  sessions on the second, so two sessions on one allocation have different peers.
- **B's data at the server.** Injection may target A's relayed addresses at the server, so a peer's QUIC is relayed
  as ChannelData or a Data indication and unwrapped onto a relayed socket. Oracle: only while that allocation stands,
  and only from B's addresses (the only ones A permits, RFC 8656 section 11.6).
- **Wrap.** An operation calls `IceHost::wrap` on a relayed socket toward B's sockets, B's address at another port
  (a permission is per address, a pair per transport address) or the attacker, with that sender's `RelayHint` kept
  or new. The oracles come from the world's own sessions, not the relay's state. Exactly the result's counter moves.
  ChannelData goes only toward the peer a live, completed session selected, under the channel the relay names now,
  with a correct header, by a served base toward the server; it then joins the wire. A Send indication goes only
  toward a pair a live session that has not failed carries. Nothing goes where no allocation stands.
- **Consent on relayed sockets.** `check_consent` now covers A's relayed sockets (based at their relayed addresses)
  and B's second socket. Every host is asked about B's sockets, the attacker, A's sockets and A's relayed addresses.
- **Encoding.** The new operations use bits no kept input used (a decoder walked all 14 corpus files), so the kept
  findings keep their meaning.

## Evidence

- **Seed `through-relay`** (seed-3738d5b2): two sessions complete through the relay. Before the removal, wraps
  toward both selected peers are Wrapped on relay 0, and are Sent on relay 1 (no channel there). After the removal,
  wraps toward session 0's peer are Dropped under the kept hint and a new one. B's QUIC reaches relayed sockets 4
  and 6.
- **Teeth.** Each of 2abe020f1's rules reverted alone fails the seed. Without the routes change on leave, or without
  the selection check in `IceRelay::channel`, the oracle "a live, completed session selected it" fails. Without the
  carried-pair check before a Send indication, "a Sent wrap toward a carried pair" fails.
- **Fuzz run** (linux-clang-fuzz, 600 s at 2 jobs, a scratch corpus): 5,536 executions, no finding. The rate is low
  because the inputs run whole relayed sessions of up to 4 KiB.
- **Builds.** The 15-input corpus replays clean on linux-gcc-debug and linux-gcc-release. The release build uses LTO,
  which has flagged this file before, and builds the target with no warning. LLVM 22 tidy is clean on the changed
  source, and the Allman check passes.
- **No board run owed.** No engine source changed.

## Next

The row's Remaining, in order: a connection's move between a direct and a relayed pair after an ICE restart (S92
decision 4).
