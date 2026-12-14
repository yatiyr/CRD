# 2026-12-14: NET-REACH, the loopback board's server-relays arm

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic).

## CI

- 49181019986 (9a2b7e52f): every finished red (16 jobs read this batch, the build lanes and both repository checks)
  fails only the register's Sudan entry: `crd-repository-tools`, `crd-check-registers` and
  `crd-comply-sanctions-import` (resolution 2830's measures ended 2026-12-11). Its linux-clang-tsan job is still
  running. 49200743697 (8c41ef47f): android and the ubuntu repository checks are red on the same entry, and 29 jobs
  are still queued. S/RES/2841 is still unpublished (ODS returns HTML; 2840 is a PDF), so every hosted lane stays red on
  that entry alone.

## What landed

- **`crd-quic-board`:** a guarded server takes `--turn N` (relay-only). It prints `port=N`, gathers, and prints its
  relayed candidate as an SDP line (`a=candidate:...`, written by `write_ice_candidate`). It then reads its client's
  candidate from its standard input, because a TURN server relays nothing from a peer without a permission. A client
  given `--peer-candidate SDP` pairs with that candidate and prints its own host candidate first. `serve_ice` now runs
  the server's gathering and the client's checks. Both ends report `relayed_path` from their own selected pair
  (`Reach::relayed`).
- **`quic_board.py`:** a fifth TURN arm, `server relays`. The driver carries each end's candidate line to the other.
  `check_turn` now reads both ends: the relaying end must show its arm's path, wraps, unwraps, DF and probes, and the
  other end must report nothing relayed. The other arms' commands and stdin are unchanged.
- **Tests:** `test_quic_board.py` covers 25 report mutations at either end, a run relaying from the wrong end, DF
  at either end, and the SDP line reader (46 tests).
- **Runs:** `--check --guarded 2 --turn`: 36 of 36 on linux-gcc-release (two loops at once), and
  `crd-net-quic-board-guarded-check` 20 of 20 on linux-gcc-public-checks. The relaying server took DONT-FRAGMENT and
  probed in every run. The file passes a clang `-fsyntax-only -Wall -Wextra`; the board is not built on the clang trees.

## Evidence (linux-gcc-release, best of 5 interleaved rounds, MiB per CPU-second, two runs)

| arm | 1 MiB windows, both ends | server end | client end | fixed 64 KiB, both ends | server end |
|---|---|---|---|---|---|
| guarded | 862, 860 | 2,113, 2,087 | 1,457, 1,463 | 518, 520 | 1,182, 1,197 |
| relayed (client relays) | 809, 809 | 1,900, 1,902 | 1,410, 1,409 | 417, 412 | 944, 935 |
| server relays | 771, 766 | 1,681, 1,665 | 1,425, 1,419 | 396, 397 | 841, 839 |

- **Server datagrams per receive:** the server reads the same per receive message whichever end relays: 31.7 and 31.2
  in this arm, against 31.8 and 32.3 in `relayed` and 39.9 and 39.6 in `guarded`. The cut is in what the relay sends,
  not in which end unwraps.
- **Unwrapping costs the receiving end 12%:** the relaying server's end reads 1,681 and 1,665 MiB per CPU-second,
  against 1,900 and 1,902 for the direct server end of `relayed` at the same datagrams per receive. On the send side,
  wrapping at the relaying client of `relayed` (1,410 and 1,409) costs about 1% against this arm's direct client.

## Next

1. CI: the rest of 49181019986 (its linux-clang-tsan permute case) and 49200743697, especially macOS's move case (a red
   prints its first refusal).
2. Profile the relayed receiver's unwrap (the server end's 12%), then the relay's sends that reach either end at about
   32 datagrams per receive against 40 direct.
