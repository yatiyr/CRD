# 2026-12-14: NET-REACH, an allocation that ends under its standing session

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic) decision 7.

## CI

Nothing to read: 49220329508, 49237617295 and 49240238187 had no finished job, and the push runs for 3e1afc3c6 and
3a9a6da3a were cancelled or pending.

## What landed

Four defects on the way from an allocation's end to its senders, fixed:

- `TurnClient::remove` started section 12.3's delete without telling `IceRelay`, so a kept `RelayHint` wrote
  ChannelData through the allocation being deleted until the answer. The client now reports Deleting and gives no
  channel and sends nothing unless allocated and unexpired. The relay ends the allocation at once and still passes the
  delete's answer on; the socket stays a channel socket until that answer.
- At an expiry's turn a hint still wrapped: its `until_ns` was the channel's expiry. The allocation's expiry now bounds
  it.
- A Send indication that ran the client's timers into its expiry ended the allocation without the host knowing: the
  session stayed Completed and the socket a channel socket. `IceHost::note_routes` now reads and polls that turn.
- After an expiry or a 437, the server's late channel data reached QUIC as a datagram of no connection, and a host
  holding a reset key answered the TURN server with a stateless reset. The loop now sends none there
  (`MultiplexHandler::turn_server`, counted as `turn_unanswered`).

New cases:

- `test_ice_host.cpp`, four causes through S85's server: expiry with the refreshes lost to 595 s; a 437 from a
  restarted server; a 437 forged while the server still holds the allocation; and a ChannelBind 400.
  - In each, a sender at the loop's turn writes on its kept hint and gets `Dropped` (on expiry, in the expiry's own
    turn).
  - The socket then names no route or consent, the session fails on `BaseLost`, and nothing more crosses.
- `test_turn.cpp`: the client reports Deleting at the 400.
- `test_io_loop.cpp`: no reset goes to the TURN server, while a peer's datagram is still answered.

## Evidence

- linux-gcc-debug (WSL): `[net-reach],[quic-client],[turn],[ice],[ice-host],[io-loop]` passed 257 of 263 cases. The 5
  failures need root here (`unshare`, `ip link`, a forged netlink message), and 1 case was skipped.
- linux-clang-fuzz: the corpus replays of `crd-fuzz-net-ice-host`, `-ice`, `-ice-relay`, `-turn` and `-turn-client`
  pass. libFuzzer on linux-clang-fuzz-search (seed 4821, into scratch directories) found nothing: `-turn-client`
  325,917 executions in 150 s, `-ice-host` 16,678 in 360 s.
- Mutants, each built alone. Counts are failed assertions in the ICE host / TURN / IoLoop cases; a dash means not
  read (those four ran before the later cases existed).

| mutant | ICE host / TURN / IoLoop |
|---|---|
| no Deleting report | 6 / - / - |
| relay ignores Deleting | 6 / - / - |
| Deleting not `released` | 4 / - / - |
| delete not a channel socket | 2 / - / - |
| `channel()` ignores state | 1 / 1 / 0 |
| send's end unnoticed | 2 / 0 / 0 |
| `live()` ignores expiry | 1 / 0 / 0 |
| hint unbounded | 1 / 0 / 0 |
| reset to the server | 0 / 0 / 6 |
| `end()` keeps routes | 3 / 0 / 0, and the existing base-lost case |

- Loopback board (the reset guard sits in `IoLoop::admit`): linux-gcc-release, MiB per CPU-second at both ends, best
  of five interleaved rounds, `--guarded 64 --baseline-guarded --relay-paths`, two runs with the programs swapped.
  Cells are this change / f722fdacb; every row is within 2%.

| row | run 1 | run 2 (swapped) |
|---|---|---|
| 1 MiB, plain | 860 / 853 | 851 / 851 |
| 1 MiB, guarded, relay attached | 851 / 850 | 843 / 839 |
| fixed 64 KiB, plain | 512 / 509 | 520 / 507 |
| fixed 64 KiB, guarded, relay attached | 502 / 493 | 503 / 497 |

## Next

- A live QUIC connection over real sockets whose allocation a 437 ends (restart `TurnServerHost`, then a second
  session's permission).
- An allocation-ending operation in `crd-fuzz-net-ice-host`.
- Then the restored base resuming its allocation by Refresh.
