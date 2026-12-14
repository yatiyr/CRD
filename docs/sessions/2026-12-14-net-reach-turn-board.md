# 2026-12-14: NET-REACH, the loopback board's TURN arms

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic),
[S85's server on the host](../design/network-foundation.md#turn-host).

## CI

- 49181019986 (9a2b7e52f): every finished red is the register's Sudan entry, `crd-comply-sanctions-import` on it, or
  `crd-repository-tools` on it. macOS passed, the move case included.
- macOS on 2f0b20e15 (job 151200083585): the log holds only `consent_refused == 0` failing as `1 == 0` at the case's
  end, with no counters, so the cause cannot be read from it. The move case now records the client's first refusal
  (step, ICE generation, active socket, fallback path) and prints it beside every client refusal check.
- linux-clang-tsan's SEGV (job 151200083632) is in `crd-hesap-tensor-permute-kernels-at-sse2`'s "permute board arms"
  case. TSan aborted on a nested bug with no stack, on a write into the binary's image. This is SIMD-PERF's code, not
  this track's.
- 49200743697 (8c41ef47f) is still queued.

## What landed

- `crd-quic-board --role turn`: S85's `TurnServerHost` on the loopback, run until its standard input closes, then
  its counters. Its users moved to `turn_users.hpp`, which has no test framework, so the tests and the board share
  them.
- A guarded client with `--turn N` relays through that server, and every session of the host uses one allocation.
  `--relay-only 1` offers no host candidate, so ICE selects the relayed pair. `--relay-only 0` offers the host
  candidate too, so the direct pair is selected while the allocation stands. `--relay-df` asks for DONT-FRAGMENT.
- `quic_board.py --turn` adds three arms: `relayed`, `relayed without DF` and `allocated`. Each runs its own TURN
  process, whose CPU the relay table reads.
- Each run is checked against its arm, by `check_turn`:
  - the path's socket;
  - datagrams wrapped and unwrapped;
  - probes only with DF;
  - nothing dropped for want of a route;
  - a relay opened and nothing truncated.
- `crd-net-quic-board-guarded-check` runs the TURN arms. The driver's unit tests cover the arms, the checks and the
  relay table.

## Evidence (linux-gcc-release, best of 5 interleaved rounds, MiB per CPU-second at both ends)

| arm | 1 MiB windows | fixed 64 KiB | data datagrams per MiB (1 MiB) | relay alone (1 MiB / 64 KiB) |
|---|---|---|---|---|
| guarded, relay-paths | 848 | 518 | 735 | |
| relayed (DF) | 676 | 378 | 737 | 1,628 / 768 |
| relayed without DF | 594 | 354 | 909 | 1,368 / 721 |
| allocated (direct) | 852 | 514 | 735 | idle |

- **An allocation held beside a direct path costs nothing measurable:** the allocated arm is within 1% of the
  guarded arm at both window sizes.
- **Without DF the path stays at 1,200 bytes:** a relayed path through a server that refuses DONT-FRAGMENT is never
  probed, so it sends 23% more datagrams per MiB.
- **At equal datagrams the relayed arm costs 20% more CPU (1 MiB windows).**
  - The server's ACKs double (17 against 8 per MiB), because the relay hands it smaller coalesced trains (29 against
    40 datagrams per receive).
  - The relayed client's system time per MiB doubles, 327 against 148 us. My reading is that the TURN listener takes
    no UDP GRO, so the loopback segments each client train for it and bills that to the client. This is not proven:
    the profile showed no kernel samples.
  - Recorded in the row's Remaining, with the GSO half.

## Next

Audit 49200743697. Then the TURN host's coalesced receives and segmented sends, proven by a kernel profile and this
board's relay table.
