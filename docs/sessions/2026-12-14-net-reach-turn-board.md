# 2026-12-14: NET-REACH, the loopback board's TURN arms

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic).

## CI

- 49181019986 (9a2b7e52f): every finished red is the register's Sudan entry. macOS passed, including the move case.
- **macOS on 2f0b20e15 (job 151200083585):** the log holds only the final `consent_refused` as `1 == 0`, so it cannot
  name a cause. The move case now records the client's first refusal and prints it beside each refusal check, for
  example "step 'ping on the new path' of generation 2, the active path on socket 0, fallback path 1" in the
  retired-at-validation section.
- **TSan SEGV in `crd-hesap-tensor-permute-kernels-at-sse2` "permute board arms" (SIMD-PERF's code), not done:**
  - It passed on linux-clang-tsan in 49115212829 and failed in 49142112301.
  - The faulting write lands in the executable's own image, about 0.9 MiB from the pc. TSan aborted on a nested bug,
    with no stack.
- 49200743697 (8c41ef47f) is still queued, and 49192866498 has not been re-read.

## What landed

- **TURN server role:** `crd-quic-board --role turn` runs S85's `TurnServerHost` on the loopback until its input
  closes. The users it shares with the tests moved to `turn_users.hpp`, which has no Catch2.
- **Client options:** a guarded client with `--turn N` relays through that server.
  - `--relay-only 1|0`: no host candidate (relayed pair), or a host candidate too (direct pair beside the allocation).
  - `--relay-df 1|0`: whether to ask for DONT-FRAGMENT.
- **Driver:** `quic_board.py --turn` adds three arms (`relayed`, `relayed without DF`, `allocated`), each with its
  own TURN process, plus a relay table. `check_turn` proves every run against its arm:
  - the path's socket and the DF the allocation took;
  - the wrapped and unwrapped counts and the probes;
  - no datagram dropped, a relay opened, nothing truncated.
- `crd-net-quic-board-guarded-check` runs the TURN arms: 30 of 30 on release under load (two loops at once), and 20
  of 20 on linux-gcc-public-checks.

## Evidence (linux-gcc-release, best of 5 interleaved rounds, MiB per CPU-second at both ends)

| arm | 1 MiB windows | fixed 64 KiB | data datagrams per MiB | relay alone, 1 MiB / 64 KiB |
|---|---|---|---|---|
| guarded, relay-paths | 848 | 518 | 735 | |
| relayed (DF) | 676 | 378 | 737 | 1,628 / 768 |
| relayed without DF | 594 | 354 | 909 | 1,368 / 721 |
| allocated (direct) | 852 | 514 | 735 | idle |

- **An allocation beside a direct path costs nothing measurable:** within 1% at both sizes.
- **Without DF the path is never probed:** it stays at 1,200 bytes, so it sends 23% more datagrams per MiB.
- **At equal datagrams, relaying costs 20%:**
  - The server ACKs twice as often (17 against 8 per MiB), because the relay's trains reach it shorter (29 against 40
    datagrams per receive).
  - The client's system time doubles (327 against 148 us per MiB). My reading is that the TURN listener takes no
    GRO, so the loopback segments the client's trains and bills the client. This is unproven, because user-only perf
    shows no kernel samples. It is now in Remaining.
- **`rebind()` is not on the per-datagram path:** it had 0 of 1,210 user samples on the relayed client. `wrap` had
  0.08%, and `IceHost::base_of`, the relayed consent check's base lookup, had 1.65%.

## Next

1. Audit 49200743697 and 49192866498.
2. Add coalesced receives and segmented sends to the TURN host, proven by a kernel profile and the relay table.
3. Add a server-relays board arm.
