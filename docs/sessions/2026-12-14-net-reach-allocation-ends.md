# 2026-12-14: NET-REACH, an allocation that ends under its standing session

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic) decision 7.

## CI

Nothing to read: 49220329508, 49237617295 and 49240238187 had no finished job (49237617295's other 14 were cancelled),
and the push runs for 3e1afc3c6 and 3a9a6da3a were superseded or still pending.

## What landed

- **Defect fixed.** `TurnClient::remove` started a delete without telling its output, so `IceRelay` learned of section
  12.3's out-of-sync delete only when it was answered. Until then a sender's kept `RelayHint` (and a fresh search,
  since `TurnClient::channel` ignored the state) wrote ChannelData through the allocation being deleted, to whatever peer
  the out-of-sync server bound that number to.
  - `TurnClient` now reports Deleting, and `channel()` returns none unless allocated.
  - `IceRelay` ends a relay whose client starts its own delete: new routes, candidates lost, and the delete's answer
    still passed on (`released`).
  - `allocated_on` keeps the socket a channel socket while the delete is unanswered, so channel data the server sends
    meanwhile is taken.
- **The real IceHost under each end**, through S85's server: a new `test_ice_host.cpp` case with four causes.
  - Expiry: A's Refresh requests are lost while consent, the permission and the channel hold to 595 s.
  - A 437 from a restarted server, met by another session's CreatePermission.
  - The same 437 forged while the server still holds the allocation.
  - A 400 to another session's ChannelBind.
  - In each, a sender at the loop's turn writes on its kept hint before the host's timers tell the sessions, and gets
    `Dropped`. A search drops too, and the socket names no route, base or consent. The session fails with `BaseLost`,
    nothing more crosses the relay, and B's QUIC relayed late never reaches the loop as B's.
  - `RelayWire` gained a restartable server, `AnswerForge`, a Refresh filter and coarse ticks for that.
- `test_turn.cpp`: the client reports Deleting at the 400, before the answer; its bound channel is none and a send is
  refused.

## Evidence

- linux-gcc-debug (WSL): the new case passed 3 of 3 runs. `[net-reach],[quic-client],[turn],[ice],[ice-host],[io-loop]`
  passed 256 of 262 cases; the 5 failures need root here (`unshare`, `ip link`, a forged netlink message) and 1 skipped.
  linux-clang-fuzz: the `crd-fuzz-net-ice-host`, `-ice` and `-turn-client` corpus replays pass.
- The `end()` mutant's binary also failed the existing base-lost case's routes check.
- Each mutant was run on its own. The counts are failures in the new ICE host case / the TURN case (the first four
  ran before the sender hook, and their TURN case was not read):
  - no Deleting report: 6 / -
  - the relay ignoring Deleting: 6 / -
  - Deleting not `released`: 4 / -
  - the delete's socket not a channel socket: 2 / -
  - `channel()` ungated: 2 / 1
  - `end()` without a new routes revision: 3 (the sender hook; without it this mutant survived)
- No board run: no per-datagram path changed. `allocated_on` reads its new term only for a relay that is not allocated,
  and `channel()` is read only on a hint's miss.

## Next

A live QUIC connection over real sockets whose allocation a 437 ends (restart `TurnServerHost`, then a second
session's permission), and an allocation-ending operation in `crd-fuzz-net-ice-host`. Then the restored base resuming
its allocation by Refresh.
