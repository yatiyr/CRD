# 2026-12-13: NET-REACH, the ICE host fuzz target's rate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Target: `crd-fuzz-net-ice-host`. The operator's note for batch 477
gives its rate as 56 executions a second at batch 461 and about 9 at batch 476.

CI: nothing from this track. The three finished reds of 49115212829 (fbf7c8802, 27 jobs still open) fail only on the
register's Sudan entry: both Repository checks lanes, and win-vs's `crd-repository-tools`. 49118033871 was cancelled.

## Where the time went, and what landed (test-only)

- **Profile.** perf on linux-clang-fuzz (Debug -O0, ASan, UBSan) put 87% of the time in the per-turn consent
  oracle. Each turn asked every socket about nine peers, under no hint and then under nine hints, and each refused
  question walked every session. `IoLoop::poll` took about 3%.
- **The change.** The oracle now reads each host's view once per turn: every socket's base, whether it is served,
  the live sessions, and which of them consents to each peer from each base. Sockets that share a base share these
  answers.
- **What still runs every turn.** The hintless `granted == consented` check, the base-lost rule and both carry rules.
- **What runs less often.** The nine-hint sweep runs only at turns whose view changed. Its expected answers are a
  function of the view.

## Evidence

| Measure (one job, -O0) | HEAD 76e8dfd97 | 93c23ae4e |
|---|---|---|
| libFuzzer 120 s from the committed corpus, `-seed=7` | 703 (5/s) | 1,932 (15/s) |
| Replay of a fixed 124-input corpus | 20.9 s | 7.75 s (2.66 s with no consent oracle) |

- **Teeth.** Every mutant still fails the committed corpus:
  - five of `IceHost::granted`: a stale hint trusted, the hint moved on a refusal, the hint moved to a non-grantor,
    an out-of-range hint refused, and the sessions below the hint skipped;
  - 2abe020f1's three relay rules, each reverted alone, and fbf7c8802's release rule;
  - three state mutants, each failing at the same oracle under the old harness and the new one: a restart that keeps
    an uncompleted predecessor, a removal that keeps its agent, and a restored base that stays lost.
- **600 s run, one job (`-seed=11`).** 5,750 executions and no finding. The corpus grew from 15 to 1,014 inputs, and
  the rate fell to 9 a second as inputs neared 4 KiB of turns; batch 476 ran 5,536 on two jobs. **The 56-a-second
  target is not met.**
- **The gap.** At -O0 the oracle is still about 5 of the replay's 7.75 s. A tree configured with `-g -O1` speeds the
  oracle and the engine alike: 2.23 s for the replay, and 7,211 executions in 120 s (59 a second, comparable to the
  15). `linux-clang-fuzz` stays at -O0 here because DIAG.10a's host check builds that preset.
- **Checks.** The corpus replays clean on linux-gcc-release, whose LTO build gives no warning. LLVM 22 tidy is
  clean. The master plan, repository, generated-file and Allman checks pass.

## Next

First the fuzz lane's optimisation, as its own commit: `-O1` (libFuzzer's documented build) for linux-clang-fuzz, or
a search preset beside it if DIAG.10a's host check must keep -O0. That commit needs 600 s at -O1 and a replay of the
corpus and every mutant there. Then the row's Remaining: the move between a direct and a relayed pair after an ICE
restart (S92 decision 4).
