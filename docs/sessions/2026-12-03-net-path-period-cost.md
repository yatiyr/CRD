# 2026-12-03: NET-PATH, the silence rule's probe period measured, its seed, and ngtcp2's migration rate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the operator's first item (85abe80a's per-packet `probe_period_ns`
through `QuicPathControl::on_sent`, left unmeasured) and the follow-up the last batches carried (ngtcp2's migration
case). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!"
Ran on this PC (WSL2 linux-gcc-release, -debug, -public-checks); no cloud machine. **CI first:** nothing to fix:
47145919752 (f46a0566) passed; 47176114382 (96cd2090) has no failed job, 18 jobs still running; 47181572795 pending.

## The probe period's cost: none measurable, nothing to fix

- win-release has no board: `crd-quic-board` builds only with a peer option, which are Linux-only. The rows ran on
  linux-gcc-release, where every earlier board row was taken.
- One binary with a temporary switch (not committed): an environment variable passed a constant instead of
  `probe_period_ns`, so the A/B had no layout floor. The two arms were interleaved within each round, 5 rounds, and
  the second run swapped the arms' order.
- MiB per CPU-second, both ends (with the period against without), mean and median of the 5 rounds:

| window | run 1 mean | run 1 median | run 2 mean | run 2 median |
|---|---|---|---|---|
| 1 MiB, tuned | 653 against 664 (-1.7%) | 643 against 648 | 646 against 648 (-0.3%) | 613 against 641 (-4.4%) |
| fixed 64 KiB | 432 against 431 (+0.2%) | 415 against 416 | 422 against 420 (+0.5%) | 408 against 418 |

  Both runs' means are within the 2% rule at both windows, so the period stays computed per packet. Run 2's 1 MiB
  median is 4.4% lower; run 1's is 0.8% lower, so the rule's two runs do not repeat it.

## Landed: the silence seed

- `fuzz_quic_pmtu.cpp` adds a sixth seed, "silence" (`seed-773b5d33e3b6a756`). Large packets alone past a 1 ms probe
  timeout start a silence, which holds the canary until one of the floor leaves. A second silence is ended by an
  acknowledgement. Large packets 2 ms apart under a 25 ms timeout then start none. The five older seeds are
  byte-identical.
- Teeth (restored, rebuilt, all 7 inputs pass): a silence that never starts fails this seed alone; one that ignores the
  probe timeout fails this seed and `canary`. `crd-fuzz-net-quic-pmtu-corpus` passes.

## ngtcp2's migration case: base rate, nothing to trace

- On HEAD's peers (4f7b8d55): the 12 "moves at" cases, which include client migration over 2% loss with either end as
  client, ran 40 times each: 480 of 480 passed. Five full runs then passed 900 of 900.
- Since 82174530, that makes 1 failure in 10 full runs (1,800 cases). Counting both, the 12 migration cases ran 600
  times with that one failure. It did not recur, so there is nothing to trace and the item closes. `check_paths` is
  unchanged.

## Next

1. The bulk gap against msquic: a fresh client profile at 1 MiB windows for its next per-packet cost.
