# 2026-12-13: NET-REACH, the ICE host fuzz target's rate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Target: `crd-fuzz-net-ice-host` (operator note, batch 477: 56
executions a second at batch 461, about 9 at batch 476).

CI: nothing from this track. The three finished reds of 49115212829 (fbf7c8802; 27 jobs still open) fail only the
register's Sudan entry: both Repository checks lanes, and win-vs's `crd-repository-tools` in
`test_the_un_embargo_is_written_from_the_resolutions`. 49118033871 was cancelled.

## Where an execution's time went

perf on linux-clang-fuzz (Debug, ASan, UBSan, libFuzzer), 30 s from the committed corpus: 87% of the time was
`check_consent`, the per-turn RFC 7675 oracle. It asked every socket (A's three and eight relayed numbers, B's two)
about nine peers, under the hintless question and then under each of nine hints. Each `IceHost::granted` that is
refused asks every session's agent. The engine's own work (`IoLoop::poll`, the TURN server, the agents' timers) was
about 3%. The rest was world setup.

## What landed (test-only)

- The consent oracle reads each host's view once per turn: every socket's base and whether it is served, the live
  sessions, and which of them consents to each peer from each base. Sockets with one base, such as every relayed
  number with no allocation, share their sessions' answers.
- The hintless question, `granted == consented`, the base-lost rule and both carry rules run at every turn, as before.
- The nine-hint sweep runs at every turn whose view changed since the last check. The answers it checks are a
  function of the view, so an unchanged view asks the same questions with the same expected answers.

## Evidence

| Measure | HEAD (76e8dfd97) | After |
|---|---|---|
| libFuzzer, one job, 120 s from the committed corpus (`-seed=7`) | 703 executions (5/s) | 1,932 (15/s) |
| Replay of a fixed 124-input corpus | 20.9 s | 7.75 s |

- Teeth: every mutant fails the committed corpus before and after the change.
  - `IceHost::granted`: a hint trusted without asking its agent, the hint moved on a refusal, the hint moved to a
    non-grantor, an out-of-range hint refused, and sessions below the hint skipped.
  - 2abe020f1's three rules, each reverted alone.
  - fbf7c8802's release rule.
- 600 s of libFuzzer on one job (`-seed=11`, a scratch copy of the committed corpus): 5,750 executions, no finding.
  The corpus grew from 15 to 1,014 inputs, and the rate fell to 9 a second as inputs grew toward 4 KiB of turns. Batch
  476 ran 5,536 executions on two jobs. The -O1 build below shared the machine for the run's first minutes.
- The rest of the gap to batch 461's 56 a second is the lane's `-O0` engine code. With this harness, a tree configured
  with `-g -O1` replays the same 124 inputs in 2.23 s (against 7.75 s). It ran 7,211 executions in 120 s, 59 a
  second. `linux-clang-fuzz` stays at -O0 in this commit because DIAG.10a's host check builds the same preset.
- The committed corpus replays clean on linux-gcc-release; its LTO build of the target gives no warning. LLVM 22 tidy
  is clean on the changed source. The master plan, repository, generated-file and Allman checks pass.

## Next

- The fuzz lane's optimisation. Either `linux-clang-fuzz` moves to `-O1`, which is libFuzzer's documented build,
  after checking what that does to DIAG.10a's host check, or a search preset gets `-O1` beside it. Then measure every
  net fuzz target's rate before and after.
- Then the row's Remaining, in order: a connection's move between a direct and a relayed pair after an ICE restart
  (S92 decision 4).
