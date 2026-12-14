# 2026-12-14: NET-REACH, an allocation's end under a live QUIC connection, and in the host fuzz target

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host) decision 4, [S92](../design/network-foundation.md#relayed-quic) decision 7.

## CI

- **49220329508 (53fe90635):** clang-cl and macOS failed on `-Wunused-but-set-variable` in `test_turn_host.cpp`
  (2eb2a1149, this track's). 2f285b8d4 fixes it.
  - Queued runs 49240238187 and 49256667001 predate the fix and will fail the same compile.
  - macOS has run no `crd-net-tests` since 2eb2a1149.
- **49200743697, linux-clang-tsan:** the permute-at-sse2 arms case passed. The only reds are the register's Sudan
  entry.

## What landed

- **Real-socket case, both roles:** a live relayed QUIC connection with S85's `TurnServerHost` restarted on its port.
  - The new server drops ChannelData while the session stands.
  - A second session's permission meets 437. The route, channel and consent go at once.
  - The session fails on `BaseLost`, and the next ping is refused by consent.
- **`crd-fuzz-net-ice-host`:**
  - It can now restart its TURN server or jump the clock 1 to 256 s.
  - A new oracle fails a session still Completed on an ended allocation's relayed address one turn later.
  - New seed `seed-733762eff53cf721`: jumps that keep consent, then a restart just before the permissions' refresh,
    then wraps under kept and new hints.
  - An empty wire datagram is now replayed with no byte flipped. It used to divide by zero (UBSan).
- **Fix 1, `IceHost::on_channel`:** channel data that the relay takes as no peer's datagram runs the allocation's
  timers. An expiry there left the socket a channel socket and the session untold. It is now noted as a send's is
  (`note_routes`).
  - Without the fix, the unit case reads `channel_sockets()` 1 and the session Completed.
  - The fuzz input that found it was lost with the lane's scratch directory. My reading is that a relay revived in
    that state hands the server's channel data to QUIC. That is not reproduced.
- **Fix 2, STUN client:** a 401 to a first Allocate, with one byte of its type flipped, was matched by ID alone. It was
  taken unverified as a success, and the unusable allocation was deleted (S91 decision 4's oracle).
  - `StunTransaction` now matches the method.
  - Under the long-term mechanism, a success to a request sent without credentials is discarded as an integrity
    failure.
  - Each rule, reverted alone, fails the new `test_stun.cpp` and `test_turn.cpp` cases.
  - The input is committed as `92049b83…`.
- **Board:** `quic_board.py --baseline-turn` runs a baseline build's TURN arms beside this tree's.

## Evidence

- **linux-gcc-debug:**
  - The STUN, TURN, ICE, net-reach, QUIC client and IoLoop cases pass 260 of 266. The 5 failures are the root-only
    cases, and 1 case is skipped.
  - The new real-socket case passes 20 of 20.
- **win-clang-cl:** 260 of 260 pass, the root-only cases skipping. The stun, turn, turn-client and ice-host corpora
  replay clean.
- **Mutants:**
  - Real-socket case: no 437 end on a permission, and the consent gate skipped on relayed sockets. Both are killed.
  - New seed: the relay's lost-base event dropped. It is killed.
  - Fuzz: `IceRelay::end` without its routes bump survives, because between turns the sessions fail in the same turn.
    The in-turn unit sender kills it.
  - None of the 16 earlier corpus inputs reaches the new operations, so their kills stand.
- **libFuzzer (seed 4821, linux-clang-fuzz-search):** three searches found the two fixes and the harness defect.
  - After the fixes, `ice-host` ran 18,631 executions in 541 s and found nothing.
  - The STUN-path targets ran 150 s each and found nothing: `stun` 17.1 million executions, `turn` 365 thousand,
    `turn-client` 322 thousand, `ice` 635 thousand, `ice-gather` 1.63 million.
- **linux-gcc-release:** the three new cases each pass 30 of 30. `crd-net-quic-board-guarded-check` passes.
- **CTest guards (linux-gcc-debug):** `crd-check-*`, `crd-no-*` and the seven touched fuzz corpora pass 25 of 26. The
  one failure is `crd-check-registers`, on the register's Sudan entry only.
- **Sibling paths:** every other `IceHost` entry into the relay already reads its allocations: `on_stun`, `send` and
  the indicate path, `poll`, `leave`, `complete`, and `lose` through `on_addresses`.
- **TURN board** (linux-gcc-release, best of 5 interleaved rounds, MiB per CPU-second, fix/parent in two runs with the
  programs swapped):
  - 1 MiB windows: relayed 770/779 and 722/725, server relays 733/770 and 739/746.
  - Fixed windows: relayed 717/733 and 733/733.
  - No arm costs more than 2% in both runs. The host was busy: the plain arm read 641 to 846 across runs.

## Next

- A restored base resuming its allocation by Refresh. macOS's first refusal, read from the next red.
- Audit the complete run dispatched on this head.
