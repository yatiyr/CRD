# 2026-12-06: NET-PATH, a turn drain read from a train's receive dispersion, held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[provenance note](2026-12-06-net-path-drain-provenance-held.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed;
version 13's regression is still live on main.** **CI:** nothing to fix: 47635552720 has 2 jobs running and none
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

| row | 2 ms fits | 2 ms 1 MiB | 3 ms fits | 3 ms 1 MiB |
|---|---|---|---|---|
| jittered, stamped | 87.7 | 87.8 | 106.5 | 80.2 |
| jittered, arm K | 100.1 | 104.0 | 95.8 | 87.5 |
| exact, stamped | 109.1 | 119.4 | 116.2 | 113.5 |
| exact, arm K | 103.2 | 120.2 | 118.3 | 116.1 |

No row drops. The lessons now read the link (126,592 jittered, 132,480 exact), yet three rows miss and 3 ms fits
and exact 2 ms fits fall: missed, held. Measured: a cap at the link's mean turn leaves a late turn (5% jitter) its
excess unsent, where a deeper cap lets the queue absorb it; exact 2 ms fits loses rate under any cap past the link
with no loss (132,480 or 160,448: 103), not the value's doing. Held: `build/track-c-pair-drain-held.diff` (arm K,
the `CRD_CAP` trace, the provenance arms). Tree and WSL release tree rebuilt from HEAD; the executor case passes.

## Next

1. CI: 47639041061's macOS lane (Apple Clang's first crd-net tests; fine-wait times), 47635552720, then the first run
   holding a48f31604 (version 16). Fix every red first.
2. The regression: the cap at what the longest recent turn drains (prediction first, on the stamped and plain
   configurations); why exact 2 ms fits loses rate under a cap past the link with no loss; a stamped `past_waits`
   bound; the turn-wait bound for a peer without the extension (also version 16's coarser peer).
3. Rotation (due next batch): ACK_FREQUENCY on by default with its four connection tests; then the version 13 note's
   Next 3.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
