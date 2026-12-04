# 2026-12-04: NET-PATH, SCReAM's losses no longer hidden behind its queue-delay reductions

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [S71](../design/network-foundation.md#scream).

## Cause (win-release, temporary counters, not committed)

- The blind SCReAM run of the LEO handover case (40 ms down, then 80 ms more delay for 100 ms, 3 s in) overflowed
  the 40 ms queue 509 times on seed 0, against 22 to 23 on seeds 1 to 3 and 39 to 40 for every aware run.
- Seed 0's overflows ran from 6.1 to 12.0 s after confirmation. The handover's losses had raised the delay target
  (section 4.5.4's competing mode, 1.5 times the queue) to 71 to 74 ms, over what the 40 ms buffer can hold. Half of
  it sits just under the full queue, so each reduction for the queue delay took about 0.3 to 3%, and growth outran it.
- Every one of those reductions stamped the time `on_lost` and `on_ecn` gate on. It came about once a smoothed RTT
  (79 ms), before the losses of packets sent ahead of it were detected: 610 of 611 losses were dropped as answered,
  and the run made one loss reduction. Each round with an overflow kept the competing mode's loss count up, which held
  the target high. Seeds 1 to 3 had no overflow before the count decayed, so their target fell back to 60 ms at 7 s.
- The drift rule's two base-delay resets (12.3 and 12.9 s, a 15 ms least-queue average past a quarter of 60 ms)
  came at the end of the episode, not its start.
- The draft (section 4.2.2.1) gates loss, CE and the queue delay only by one reduction a smoothed RTT. Cerid keeps RFC
  9002's recovery period for losses and CE, but only a reduction for a loss or CE starts it now (`m_recovery_ns`,
  exported as `recovery_start_ns`). SCReAM's object grows to 944 bytes.

## Landed

- `congestion.cpp`: the recovery stamp. `test_scream.cpp`: a loss and classic CE of a packet sent before a reduction
  for the queue delay take 0.7 and 0.8, and one sent before the loss or CE reduction starts no other.
- `test_quic_congestion.cpp`: `LeoRun::overflowed`. On every seed and for both SCReAM and GCC, the blind run overflows
  no more than the aware run, and the aware run ends sooner. Before, only GCC's end was checked per seed.

## Evidence

- After: blind overflows 21, 22, 23, 23 (aware 40, 39, 40, 39; GCC 0 both). Ends blind 14,401, 14,401, 14,397,
  14,393 ms, aware 14,350, 14,334, 14,333, 14,336 (before, blind was 5 ms sooner on seed 0). Lead after the handover
  71 to 76 KB (48 to 52 before). Least target 16 to 21% higher with the schedule.
- Teeth: the old gate fails the unit case (35,595 > 28,388 bytes for the loss, > 32,100 for CE) and the overflow check
  on seed 0 only (509 > 40). Losses never filtered by the stamp fail the second recovery check.
- Moved: beside CUBIC, SCReAM keeps 10.0% (4.4% with a fixed target) instead of 16.4% (4.2%). The old build answered
  3 of the run's 59 losses in 90 s and hid 54. The new build answers with 9 reductions for 31 losses. The share's floor
  moves from 15% to 9%, with that reason in the case. The other S71 rows read the same (expansions diffed).
- crd-net-tests win-release: 1,273 cases, 1,266 passed, 7 skipped; the 14 `[handover]` cases pass; the
  `crd-fuzz-net-congestion` corpus replays clean. LLVM 22.1.8 tidy is clean on the three files.

## Next

The CI read in run 47228154795 (win-asan shards) and the first finished runs containing 1445af13 and 550cdf96, then
the bulk gap's server wake per train.
