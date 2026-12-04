# 2026-12-04: NET-PATH, SCReAM's losses no longer hidden behind its queue-delay reductions

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [S71](../design/network-foundation.md#scream).

## Cause (win-release, temporary counters, not committed; times from confirmation)

- The blind SCReAM run of the LEO handover case (40 ms down, then 80 ms more delay for 100 ms, 3 s in) overflowed the
  40 ms queue 509 times on seed 0, against 22 to 23 on seeds 1 to 3 and 39 to 40 for every aware run.
- Seed 0's overflows ran from 6.1 to 12.0 s. The handover's losses had raised the delay target (section 4.5.4's
  competing mode) to 71 to 74 ms, beyond the 40 ms buffer, so the 73 reductions for the queue delay then took a
  median 0.8% (at most 3.9%) and growth outran them.
- Each of them stamped the time `on_lost` and `on_ecn` gate on, about once a smoothed RTT (79 ms) and before the
  losses of packets sent ahead of it were detected: 610 of 611 losses counted as answered. Each overflow round kept
  the competing mode's loss count up, which held the target high; seeds 1 to 3 had no overflow before it decayed.
- The client's drift reset (section 4.5.1) at about 11.9 s halved its rate for 0.2 s and ended the episode.
- The draft (section 4.2.2.1) gates a loss, CE or the queue delay only by one reduction a smoothed RTT. Cerid keeps
  RFC 9002's recovery period for losses and CE, now started only by a reduction for one (`m_recovery_ns`, exported as
  `recovery_start_ns`). SCReAM grows to 944 bytes.

## Landed

- `test_scream.cpp`: a loss and classic CE sent before a queue-delay reduction take 0.7 and 0.8; one sent before
  the loss or CE reduction starts no other recovery. `test_quic_congestion.cpp`: `LeoRun::overflowed`; on every seed,
  for SCReAM and GCC, the blind run overflows no more than the aware run and ends later (GCC only, before).

## Evidence

- Blind overflows 21, 22, 23, 23 (aware 40, 39, 40, 39; GCC none), all 0.4 to 0.5 s after the client's one drift
  reset near the end, whose new base holds the standing queue. Ends: aware 51 to 67 ms sooner on every seed (seed 0
  was 5 ms later). Lead after the handover 71 to 76 KB (48 to 52). Least target 16 to 21% higher with the schedule.
- Teeth: the old gate fails the unit case (35,595 > 28,388 bytes for the loss, > 32,100 for CE) and the overflow
  check on seed 0 only (509 > 40); losses never filtered fail the second recovery check.
- Moved: beside CUBIC, 10.0% (4.4% fixed) instead of 16.4% (4.2%). The old gate answered 3 of 59 losses in 90 s,
  hiding 54; now 9 reductions answer 31. The draft's own gate keeps 6.1% (3.8%). The floor moves from 15% to 9%.
  The other S71 rows read the same (expansions diffed).
- crd-net-tests win-release: 1,273 cases, 1,266 passed, 7 skipped; 14 `[handover]` pass; the congestion corpus
  replays clean; libFuzzer 300 s (linux-clang-fuzz, seed 1, scratch output): 636,586 runs, no finding. LLVM 22.1.8
  tidy is clean. In the partly built win-release tree, `crd-check-isa-isolation` and `crd-check-diag-runbooks` fail
  on objects and tests that tree never built; nothing they name is in this change.

## Next

CI: run 47228154795's win-asan shards, the first finished runs containing 1445af13, 550cdf96 and a431b572. Then the
bulk gap's server wake per train.
