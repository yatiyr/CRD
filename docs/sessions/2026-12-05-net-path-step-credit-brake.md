# 2026-12-05: NET-PATH, the byte-paced step's losses traced to a credit brake and a recovery stall

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two. This batch follows up the
[dark-return note](2026-12-05-net-path-dark-return-renew.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Everything ran on this PC (WSL2 linux-gcc-release); no cloud
machine; no engine change landed. **CI:** nothing to fix. 47493660669 (883a24bb) passed all 26 jobs. 47510340585 has
no failed job (14 jobs still running). The scheduled complete run 47514834890 on 3d497002, which holds TSan,
public-checks and win-debug-scalar, is queued.

**One binary, four arms.** The executor case was traced with both pace verdicts computed in `take_update`, chosen by
environment, and each turn's window, flight, credit room and drops recorded
(`arms/2026-12-05-window-byte-pace-step-trace.diff`). The arms are HEAD, the byte-paced step, and a 4x (credit-free)
window under each rule. The case's windows start at their maximum, so only the step (2 or 8) differs between rules.
Rows below give rate in MB/s, drops, reductions and first-slow-start drops.

| row | HEAD | arm | credit-free |
| --- | --- | --- | --- |
| 1 ms, window fits, CUBIC exact / jittered | 105.3, 100.6 (0 drops) | 120.3, 119.6 (0) | 120.1, 115.8 (222, 227) |
| 1 ms, 1 MiB, CUBIC exact | 119.7 / 128 / 0 / 128 | 116.2 / 192 / 3 / 144 | 119.0 / 199 / 2 / 174 |
| 1 ms, 1 MiB, jittered | 118.8 / 53 / 0 / 53 | 112.8 / 82 / 1 / 82 | 116.6 / 227 / 1 / 227 |
| 60 Hz exact, served, jittered: first drops | 115, 107, 109 | 107, 230, 229 | 237, 237, 220 |
| 60 Hz total drops; rate | 218, 213, 172; 11.9, 11.8, 12.0 | 208, 389, 379; 11.8, 11.8, 11.6 | 327, 329, 288; 12.0, 12.0, 11.9 |
| 500 us 64 KiB (versions 10, 11) | 27.0, 32.8 | 28.4, 39.8 | at 256 KiB: 93.7, 92.2; arm 120.3 |

**60 Hz row 2's first slow start, explained.** The arm's 230 drops before the first reduction equal the credit-free
window's own (237). HEAD's 107 is credit acting as a congestion brake: its half steps hold the flight under the
queue. The step itself adds no first slow-start loss.

**The 1 MiB gap, traced (CUBIC exact).** A 1 MiB window is 1.35 times the path (250 KB in the link plus the 512 KiB
queue). HEAD's half-step sawtooth keeps the flight between 460 and 620 KB after the first slow start, with no loss
and no reduction. Under the arm, the eighths let the flight climb from 376 to 836 KB (cwnd 1.31 MB after its first
reduction from 1.88 MB) until the queue overflows at 310 ms. The loss then pins the read offset behind the hole: credit
room is 0 for 6 turns, and the flight drains from 836 KB to 31 KB before the repair arrives. That takes 3 reductions
where the credit-free window takes 2 and never stalls. The gap to credit-free is therefore a flow-control stall in
recovery, which any window near the path's capacity has. It is not the step's pace verdict.

**Held,** under this batch's rule: every row within 2% of HEAD, or equal to the credit-free control. The arm still
gains 14 to 21% where the window fits the path and on the 64 KiB rows, and still loses 3 to 5% at 1 MiB.

## Next

1. CI: 47510340585's running jobs; the scheduled run 47514834890 (TSan ring case, public-checks board time,
   win-debug-scalar DX12) and the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002 and 1c6a0ed2.
2. Rotation (next batch): the startup chain's item 4. BBR stays one in three, with a new oracle each time.
3. Bulk gap: the recovery stall. A loss under a window near the path drains the flight. Measure a sender that
   keeps the window's tail for repairs, and a receiver whose step returns to halves after a loss, against all six
   rows. Then land the step with its unit cases (a read past the share, a blocked update under it, a window the step
   does not divide, RTT 0, the division never reached at window 0) and `fuzz_quic_stream`. Then the written rule's
   asking row, `lowered >= 2`, SCReAM and the held writer.
4. Carried: the dark path's 1.43 s to clear; the client's system time per call; the unbounded shape; a second 1 MiB
   run; the lossy netem and split rows; the 200 ms row's asks and room arm; SCReAM's seed 2; the `WSAPoll` tail; timer
   cost and wake latency; the tail drop's undo; ACK_FREQUENCY on by default; macOS waits; a coarse host's fair share;
   single-datagram loss.
