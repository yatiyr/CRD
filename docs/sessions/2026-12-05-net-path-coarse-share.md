# 2026-12-05: NET-PATH, a coarse host's share of a shared bottleneck is drop-tail's cost to its burst

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), rotation's other-item turn (a coarse host's fair share). User decision
on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and
-debug; no cloud machine. **CI:** nothing to fix: 47510340585 and 47514834890 have no failed job (5 and 20 running).

**Measured** (`run_flows`, 1 Gbit/s, 256 and 512 KiB drop-tail, NewReno and CUBIC; first flow's share, %; 20 s at
1 ms each way, 120 s at 10 ms; scratch diff `~/cerid-track-c-build/arms/2026-12-05-coarse-share-arms.diff`):

| arm | 1 ms each way | 10 ms each way |
| --- | --- | --- |
| 1 ms host beside an exact host (HEAD) | 16.8-23.9 | 14.5-27.9 |
| the same, cap ignored and `teach_train` off (every loss a congestion event) | 17.9-24.3 | 17.2-30.5 |
| two exact hosts | 43.6-51.7 | 44.7-55.5 |
| version 7 1 ms host beside an exact host | 9.6 | 9.7-11.6 |
| two 1 ms hosts half a turn apart (HEAD; plain control) | 49.6-51.0; 49.1-50.9 | 45.5-54.1*; 48.6-50.3 |
| two 1 ms hosts on one turn, the first sent first (HEAD; plain) | 98.4-98.9; 86.8-88.8 | 95.5-99.4*; 85.6-92.6 |

\* 20 s runs. List order, start offsets (0.37, 0.78 ms) and a 0.5 ms phase move the mixed row by at most 4 points
(10 ms: 5.4), so it is not an artefact.
- Cause: the plain control takes the same share, so no train-cap rule moves it (correcting the 2026-12-01 note's "the
  cap starves it"). The 1 ms host reduces 104 to 132 times against the exact host's 29 to 35 (1 ms, 256 KiB, 20 s)
  under either rule, and on HEAD 365 of its 458 drops (NewReno) are past its train's first 12 KB: the turn burst's
  tail meets the queue the exact host keeps full.
- One turn, two connections in a fixed order: HEAD's leader never reduces, every loss read as a train probe's (0 to 5
  probe, 5 to 9 drained, 38 to 215 in a taught period) while the other reduces 97 to 937 times.

**Landed:** `Flow::set_turn(period, phase)` (phase 0 gives the same instants; full `[net]` release, 1086 cases, passes)
and the case "a host on a 1 ms timer shares a drop-tail bottleneck evenly with another half a turn apart, and beside
an exact-timer host keeps at least version 7's share" (thousandths at 10 s: exact pair 509 and 531, half-phase pair
499 and 504, mixed 194 and 186, version 7 95; integer arithmetic only; 3.2 s on debug).
**Remedies, unmeasured:** the host interleaving the trains of the connections due in one turn (whether `QuicHost`
sends each whole is the first read), then kernel-paced sends (Linux `SO_TXTIME` with fq; Windows has none). The
one-turn leader's zero reductions are an oracle for the drain-excuse discriminator.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12);
   the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 and this case (MSVC, ARM64, ASan, TSan).
2. Bulk gap (two batches): the [drain-excuse note](2026-12-05-net-path-drain-excuse.md)'s Next 3, plus this oracle.
3. Rotation: the startup chain (flight-in-use note's Next 3); then the share's remedies, BBR (one in three, a new
   oracle), ACK_FREQUENCY on by default, macOS waits.
4. Carried: the drain-excuse note's Next 4, and single-datagram loss.
