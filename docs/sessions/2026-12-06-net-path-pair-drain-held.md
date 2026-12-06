# 2026-12-06: NET-PATH, a turn drain read from a train's receive dispersion, held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[provenance note](2026-12-06-net-path-drain-provenance-held.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed;
version 13's regression is still live on main.** **CI:** nothing to fix: 47635552720 has 2 Windows jobs running and none
failed; 47637874725's only red is macOS, the six sites 33110b88a fixes; 47639041061 and 47643686865 are queued.

**Gates fixed from HEAD first** (the held phase oracle's INFO): phases 110.3, 116.8, 112.3, 99.6 MB/s, so the jittered
1 ms host must reach 99.3, 105.1, 101.0 and 89.6 (2 ms fits, 2 ms 1 MiB, 3 ms fits, 3 ms 1 MiB) with at most 67, 18,
0 and 0 drops. HEAD: 91.8, 90.4, 82.1, 81.8, no drops. These bounds stay fixed even when an arm moves the exact rows.

**Cap trace (`CRD_CAP`), HEAD against arm P (no lesson):** exact 2 ms fits keeps 160,448 after its loss under P
(103.3 MB/s) where HEAD cuts it to 108,928 (111.7); 2 ms 1 MiB 129,536 (106.1) against 114,816 (117.3). The jittered
3 ms lessons read 78,016 and 85,376 (62 to 68% of 125,000 a turn) and hold the cap there; under P 259,072 to 350,336.

**Arm K (one arm), gate unchanged:** the lesson's value is a train's receive dispersion (bytes between two stamped
packets of one train over their receive gap, the largest of this round or the last) times the turn, measured against
its own stamped baseline (`CRD_ARM_T`, `CRD_ST`, `CRD_ANSWER`). Prediction, written first: lessons near 123,648, all
four jittered rows at their bounds with no drop, no exact row lower.

2 and 3 ms rows, jittered then exact (fits, 1 MiB, fits, 1 MiB), stamped baseline to arm K, MB/s: jittered 87.7 to
100.1, 87.8 to 104.0, 106.5 to 95.8, 80.2 to 87.5; exact 109.1 to 103.2, 119.4 to 120.2, 116.2 to 118.3, 113.5 to 116.1.
This baseline carries receive timestamps (arm K reads them): without them the provenance note's form reads 3 ms fits
90.4 and exact 3 ms 1 MiB 114.4, the other cells to the digit (rerun here).
No row drops. Arm K ran on the stamped configuration only. Its lessons over-read the link (126,592 jittered and
132,480 exact against 125,000 a turn, 1.3 to 6% above), yet three rows miss and 3 ms fits and exact 2 ms fits fall:
missed, held. So arm K tested a cap past the link, not at it, which is also where exact 2 ms fits loses rate without
jitter or loss (132,480 or 160,448: 103); one unexplained cause may cover both. Inferred, not traced: a late turn's
excess goes unsent under a cap near the mean turn. The 1 ms and startup rows, same configuration, baseline to arm K:
1 ms fits 100.2 to 111.4, 1 MiB 100.6 to 119.9; jittered 105.5 to 106.5, 118.6 (38 drops) to 118.1 (0); 500 us 63
drops (47 first) to 51 (1 first), served 500 us 132 first both, 750 us 97.0 to 119.9 MB/s, served 750 us 187 both.
Held: `build/track-c-pair-drain-held.diff` (arm K, the `CRD_CAP` trace, the provenance arms). Tree and WSL release
tree rebuilt from HEAD; the executor case passes.

## Next

1. CI: 47639041061's macOS lane (Apple Clang's first crd-net tests; fine-wait times), 47635552720, then the first run
   holding a48f31604 (version 16). Fix every red first.
2. The regression: first why exact 2 ms fits (phase-locked) loses rate under a cap past the link with no loss (link
   idle per turn and flight against window at caps 108,928 and 132,480); then a cap at what the longest recent turn
   drains (prediction first); the link's rate over a proven-busy span (arm K read dispersion, not a busy span); the
   stamped 1 ms fits row (105.5 against 118.9 unstamped); a stamped `past_waits` bound; the turn-wait bound for a
   peer without the extension (also version 16's coarser peer).
3. Rotation (due next batch): ACK_FREQUENCY on by default with its four connection tests; then the version 13 note's
   Next 3.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
