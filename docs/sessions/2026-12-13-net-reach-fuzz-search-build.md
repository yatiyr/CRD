# 2026-12-13: NET-REACH, the fuzz search build and the board check's trim evidence

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). The previous batch's follow-ups, CI first.

## CI

- **Register reds.** Every red job of 49102671745 (27) and 49115212829 (8 so far) fails on the register's Sudan entry
  (`un.res-2830-2026.sudan-renewal`, ended 2026-12-11), and one of 49102671745 on TP-5 as well.
- **The one other red.** `crd-net-quic-board-check` failed on linux-gcc-public-checks of 49102671745 (015e62bdd): in 3
  runs the no-offload server began no burst 300 ms apart with its trim due. It passed on b182f97e3, faf482fe9 and
  4cc4b4a49, and no code on the plain path changed since.
- **Not reproduced on HEAD in 76 runs.**
  - The release and public-checks trees, up to 14 boards at once.
  - Six boards at once pinned to 4 CPUs.
  - The real CTest 12 times beside two full `--check --cross` boards on the same 4 CPUs.
- **The bound stays.** Each end of `crd-quic-board` now reports what decided `due`: `probe_least_ns`, the least
  probe period a counted burst began with, and `idle_most_ns`, the longest idle before one. A long gap's failure names
  both for each run. With `--gaps 20,30` the check fails as expected: probe periods of 26.3 to 52.7 ms against
  30 ms idles. Two new `test_quic_board.py` cases cover the message and the owed keys.

## The search build

- **The preset.** `linux-clang-fuzz-search` inherits `linux-clang-fuzz` with `-g -O1` for C and C++, libFuzzer's
  documented build. It is diagnostic-tier (`ci-tiers.json`, the exact-set test, `ci-tiers.md`). `linux-clang-fuzz`
  stays at `-O0`, because DIAG.10a's host check repeats its rounds' exposure on it.
- **Rate.** `crd-fuzz-net-ice-host`, one job, `-seed=11`, 600 s from the committed corpus:

  | Build | Executions | Rate | Corpus |
  |---|---|---|---|
  | `-O0`, 93c23ae4e's note | 5,750 | 9/s | 15 to 1,014 |
  | `-O1` search build | 23,078 (570.9 s) | 38/s | 15 to 1,470 |

  No finding. Batch 461's 56 a second is still not met; its target was a smaller world, with no relay, one socket
  at B and fewer oracles.
- **Where the time goes at `-O1`.** perf over a replay of the 1,470-input working corpus (45 s, clean) puts about 40%
  in the consent questions:
  - the oracle's `check_consent`;
  - `IceHost::granted`;
  - `IceAgent::consent`'s walk of its valid pairs, including the coverage hooks on their 8-byte compares.

  The setup's allocations take about 4% more.
- **Teeth at `-O1`.** HEAD replays the committed corpus clean. Each of the 12 mutants still fails it:
  - five of `IceHost::granted`;
  - 2abe020f1's three relay rules;
  - fbf7c8802's release rule;
  - the three state mutants: an uncompleted predecessor kept, a removed agent kept, and a restored base staying lost.

## Next

- A connection's move between a direct and a relayed pair after an ICE restart (S92 decision 4). It needs
  per-path relayed limits in `QuicConnection`: no PMTU probes and the 4-byte cut. It also needs the host's send
  room to carry the header whatever the active path.
- The fuzz rate's lever: `IceAgent::consent`'s lookup, a per-datagram path for guarded connections, so the board
  measures it.
- Read the board check's next hosted run.
