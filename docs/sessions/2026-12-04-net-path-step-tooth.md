# 2026-12-04: NET-PATH, the L4S step case's alpha / 4 tooth on every seed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Operator order: the [seeded bounds](2026-12-04-net-path-seeded-bounds.md)
batch loosened Prague's step bound to the step plus three datagrams, and the end-to-end case stopped catching a reduction
weakened to alpha / 4. Restore that tooth on all four seeds by fixing the measurement. User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2
linux-gcc-release and -debug); no cloud machine.
**CI first:** nothing to fix: 47176114382 (96cd2090) has no failed job, 10 jobs still running; 47203734610 and
47200107279 cancelled; 47205023239 (b8f8e845) pending.

## Landed (test only)

- The fixture (`quic_connection_fixture.hpp`) also records the queue as data datagrams (1,200 bytes or more) find it:
  the most, how many arrived, and how many found more than the CE step. An acknowledgement no longer sets the maximum.
- Prague's step case, per seed: the data datagrams' queue is at most two steps (4,000 bytes, the old bound), and at most
  one data datagram in eight finds the queue past the step. The bound on any arrival and every other check stay.

| Seed | HEAD: any / data max (bytes) | HEAD past the step | alpha / 4: data max | alpha / 4 past the step |
|---|---|---|---|---|
| 0 | 4,512 / 3,683 | 289 of 2,924 (9.9%) | 3,956 | 418 of 2,926 (14.3%) |
| 1 | 3,519 / 3,519 | 264 of 2,924 (9.0%) | 4,158 | 453 of 2,926 (15.5%) |
| 2 | 3,416 / 3,416 | 275 of 2,924 (9.4%) | 4,125 | 473 of 2,922 (16.2%) |
| 3 | 3,543 / 3,543 | 298 of 2,922 (10.2%) | 4,027 | 442 of 2,926 (15.1%) |

- Why the share: Prague's reduction of alpha / 2 is regrown at one datagram a round, and the queue stays past the step
  only during the round the marks take to act. Halving the cut halves the cycle, so the share rises by about the square
  root of 2 (measured 1.44 to 1.72 times). Alpha moved from 0.081 to 0.090 on HEAD to 0.150 to 0.172 under the fault.
- Teeth: with alpha / 4, the share check fails all four seeds and the data maximum fails seeds 1 to 3. With CE ignored,
  seeds 0 to 2 fail the overflow, both queue bounds, the share (every data datagram past the step), alpha and the CUBIC
  ratio (data queue 151,712 to 154,656 bytes); seed 3 fails the overflow (the output was cut there).
- PMTU one-end fall, broken rule: suspicions required to span two round trips instead of one (`quic_pmtu.cpp`). It is
  found in 137.4, 137.4, 150.3 and 150.3 ms (seeds 0 to 3), 80 ms after the first canary. The old 110 ms bound (seed 0)
  caught it. The 120 ms bound and the 41 ms canary check catch it on every seed. HEAD: 97.4, 97.4, 110.3 and 110.3 ms,
  each 40.0 ms after its canary. The [seeded bounds](2026-12-04-net-path-seeded-bounds.md) note covers the canaries-off
  fault: the old bound caught it on seed 0 (120.4 ms), and the new checks catch it on all four seeds. Seeds 2 and 3
  sit 9.7 ms under the 120 ms bound, closer than seed 0 sat to the old 110 ms (12.6 ms). Any further delay of the
  verdict after the canary also fails the 41 ms check.
- win-clang-cl builds crd-net-tests with no warning. The step case passes with 42,231,852 assertions, the same count as
  on Linux, so it follows the same trajectory. The three tags pass with 181,577,122 assertions, also the Linux count.
  LLVM 22 tidy is clean on both touched files, and clang-format (20.1.8) changes none of the added lines.
- `[prague],[quic-pmtu],[quic-ecn]`: 63 cases pass on linux-gcc-release and -debug, after both faults were removed and
  both lanes rebuilt.

## Next

1. The bulk gap against msquic: the client's next per-packet cost (write_packet's own 7.0%, write_streams 4.4%).
