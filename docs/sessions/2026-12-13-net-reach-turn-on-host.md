# 2026-12-13: NET-REACH, TURN on the host's sockets

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host).

CI: nothing from this track. All 27 failed jobs of 49062956894 (4cc4b4a49) fail only the register's Sudan entry
(S/RES/2841 still HTML in ODS, 2840 a PDF) and the tests reading it, TP-5/TP-17, or the arm64 wait case before
ac8a2a67d. linux-gcc-public-checks passed the crate interop there: the server-close hold's first hosted proof.

## What landed

- `IceHostConfig::relay` and `clock`: one `IceRelay` over the host's bases (a gained slot's too), every full session
  a user, a full agent's permits the host's (`permits()`); TURN messages to the relay, Binding kept by gatherers and
  agents; channel data offered only on sockets the handler names (`MultiplexHandler::on_channel`,
  `channel_sockets()`); relayed STUN to its session on the relayed base, relayed sends through the relay; gathering's
  end after the Allocates; completion binds the channel; failure and `remove` leave (`remove` at the loop clock's
  time, flushing at once); an agent added already completed or failed takes no relay; `on_candidate` carries the
  related address.
- Fixed from `crd-fuzz-net-ice-host`: `IceAgent::check_ready` counted a Frozen pair ready behind a Waiting pair whose
  permission was in flight (a past deadline, a busy host); a removal's deletes went beside the next turn's
  transaction. A 437 after a replayed Allocate made the server a stale allocation is due: the oracle excludes it.

## Evidence

- win-debug, nine ICE/TURN/loop tags: 222 cases pass. linux-gcc-debug: `crd-net-tests` 1,508 of 1,516 (8 root-only
  skips). linux-gcc-release (LTO) builds `crd-net-tests`, `crd-quic-board` and the fuzz target clean.
- New cases: behind a firewall through S85's server, 40 s of channel-data consent (at least 12 each way, RFC 7675's
  6 s bound), the candidate signalled at the Allocate's turn with its related address, the gatherer keeping Binding;
  the per-socket gate (loop and host); a shared allocation, a freed index rejoining, deletes on the floor; a gained
  base's allocation; a joiner waiting for an unanswered delete (no 437); a lost base failing its session at the next
  turn; refusals (permits elsewhere, lite, failed, too many servers); the agent's readiness.
- Mutations: 28, one per rule, each fails a case (the delete wait with both of its guards removed). LLVM 22 tidy
  clean on every changed source and header. Fuzz: 600 s twice at seeds 9191 and 7373, 2 jobs each, 34,729
  executions, no finding after the fixes; five findings adopted, a `relayed` seed. No input completes through the
  relay yet (direct A-B paths win), so ChannelBind and honest ChannelData are not fuzzed: a Remaining item.

## Board

`quic_board.py --guarded 64 --baseline-guarded`, linux-gcc-release, HEAD against b182f97e3, both ends' MiB per
CPU-second, best of five interleaved rounds, run 2 with the programs swapped: every row within the two-run 2% rule.
A relaying socket's direct QUIC has no row yet: no board arm holds an allocation (it comes with the relayed rows).

| row | run 1 head / base | run 2 head / base |
|---|---|---|
| 1 MiB, unguarded | 870 / 870 | 878 / 871 |
| 1 MiB, guarded by 64 sessions | 866 / 863 | 868 / 867 |
| fixed 64 KiB, unguarded | 519 / 522 | 530 / 522 |
| fixed 64 KiB, guarded | 510 / 511 | 518 / 514 |

## Next

QUIC on a selected relayed pair (S91 decision 1) with the relayed rows and a relaying socket's direct QUIC on the
loopback board; the fuzz target's relayed completion.
