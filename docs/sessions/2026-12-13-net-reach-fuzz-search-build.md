# 2026-12-13: NET-REACH, the fuzz search build and the board check's trim evidence

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). The previous batch's follow-ups, CI first.

## CI

- Every red job of 49102671745 (27) and 49115212829 (8 so far) fails on the register's Sudan entry
  (`un.res-2830-2026.sudan-renewal`, ended 2026-12-11); one of 49102671745 fails on TP-5 as well.
- One other red: `crd-net-quic-board-check` on linux-gcc-public-checks of 49102671745 (015e62bdd, the first hosted
  public-checks run after S91). In 3 runs the no-offload server began no burst 300 ms apart with its trim due.
- **Reading the diff found no behavioural change on a plain connection.** Since b182f97e3's pass, `QuicHost::drain`
  takes its room through `headroom`, `SendQueue::push` has an offset, and the loop's deliver was split. b182f97e3 was
  not run under the failing conditions.
- **Not reproduced in 76 runs on HEAD.** 64 were bursts-only on the release tree (up to 14 at once, 6 on 4 pinned
  CPUs). 12 were the real CTest on the public-checks tree beside two full `--cross` boards on the same 4 CPUs.
- **The bound stays.** Each end of `crd-quic-board` reports what decided `due`: `probe_least_ns` and `idle_most_ns`.
  A long gap's failure names both for each run. `--gaps 20,30` shows it, with probe periods of 26.3 to 52.7 ms
  against 30 ms idles. Two `test_quic_board.py` cases cover it.

## The search build

`linux-clang-fuzz-search` is `linux-clang-fuzz` at `-g -O1` (C and C++), diagnostic-tier. The `-O0` preset stays for
DIAG.10a's host check. `crd-fuzz-net-ice-host`, one job, `-seed=11`, 600 s from the committed corpus:

| Build | Executions | Rate | Corpus |
|---|---|---|---|
| `-O0`, from 14cb80965's note (not run again) | 5,750 | 9/s | 15 to 1,014 |
| `-O1` search build | 23,078 (570.9 s) | 38/s | 15 to 1,470 |

- **Findings.** None. Batch 461's 56 a second is still not met.
- **Profile.** perf at `-O1` over a replay of the working corpus puts about 40% in the consent questions: the oracle's
  `check_consent`, `IceHost::granted`, and `IceAgent::consent`'s walk of its valid pairs.
- **Teeth.** Twelve mutants were written again from the earlier notes' descriptions, and each fails the committed
  corpus at `-O1`. Five are of `granted`, at the consent oracles. Three are the relay's rules and one the release rule,
  each at its own oracle. The three state mutants are an uncompleted predecessor kept (consent oracle), a removed agent
  kept (the 5 ms floor) and a restored base left lost (the base-lost oracle).
- **Restored tree.** Rebuilt at HEAD, the tree replays the corpus clean.

## Next

The move between a direct and a relayed pair after an ICE restart (S92 decision 4). It needs per-path relayed limits
in `QuicConnection` (no PMTU probes, the 4-byte cut) and header room whatever the active path. Then
`IceAgent::consent`'s lookup, measured on the board. Then the board check's next hosted run.
