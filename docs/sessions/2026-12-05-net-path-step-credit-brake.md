# 2026-12-05: NET-PATH, the byte-paced step's first slow-start loss is the controller's, not the step's

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two, after the
[dark-return note](2026-12-05-net-path-dark-return-renew.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47493660669 (883a24bb) passed all 26 jobs; 47510340585 has no failed job (13 running).

**Trace** (`arms/2026-12-05-window-byte-pace-step-trace.diff`): one binary computes both pace verdicts in
`take_update`, picked by environment, and records each turn's window, flight, credit room and drops. Arms: HEAD, the
byte-paced step, and a 4x (credit-free) window under each rule, identical under both. The case's windows start at
their maximum, so only the step (2 or 8) differs. Cells: MB/s / drops / reductions / first-slow-start drops.

| row | HEAD | arm | credit-free |
| --- | --- | --- | --- |
| 1 ms, window fits, CUBIC exact / jittered | 105.3, 100.6 (0 drops) | 120.3, 119.6 (0) | 120.1, 115.8 (222, 227) |
| 1 ms, 1 MiB, CUBIC exact | 119.7 / 128 / 0 / 128 | 116.2 / 192 / 3 / 144 | 119.0 / 199 / 2 / 174 |
| 1 ms, 1 MiB, jittered | 118.8 / 53 / 0 / 53 | 112.8 / 82 / 1 / 82 | 116.6 / 227 / 1 / 227 |
| 60 Hz exact, served, jittered: first drops | 115, 107, 109 | 107, 230, 229 | 237, 237, 220 |
| 60 Hz total drops | 218, 213, 172 | 208, 389, 379 | 327, 329, 288 |
| 60 Hz rate | 11.9, 11.8, 12.0 | 11.8, 11.8, 11.6 | 12.0, 12.0, 11.9 |
| 500 us 64 KiB (versions 10, 11) | 27.0, 32.8 | 28.4, 39.8 | at 256 KiB: 93.7, 92.2; arm 120.3 |

**60 Hz row 2's first slow start, explained.** The arm's 230 drops before the first reduction are the credit-free
window's own (237): HEAD's 107 is credit braking the controller, its half steps holding the flight under the queue.

**The 1 MiB gap, traced on CUBIC exact only.** A 1 MiB window is 1.35 times the path (250 KB in the link plus the
512 KiB queue). After its train-probe losses HEAD stays in slow start (no reduction), credit holding the flight
between 462 and 620 KB (every eighth turn sampled). The arm's eighths let it climb again to 836 KB. Each of its
three loss episodes is followed by 5 to 7 turns with no credit room. The credit-free window has the same three
episodes and never runs out of room over the whole run, yet its flight drains too (to 8 KB after its last).
The difference is one more reduction: the arm's last episode cuts twice (1.33 to 0.93 MB at turn 317, then to
0.65 MB at 325, inside the credit-0 turns), where the control's cuts once. The cause of that second cut is open.
On the 60 Hz and jittered 1 MiB rows the arm's episodes are also each followed by 2 to 10 credit-0 turns; their
extra drops against the control are not traced.

**Held,** under this batch's rule: every row within 2% of HEAD, or equal to the credit-free control. The arm still
gains 14 to 21% where the window fits the path and on the 64 KiB rows, and still loses 3 to 5% at 1 MiB.

## Next

1. CI: 47510340585's running jobs; the scheduled run 47514834890 (TSan ring case, public-checks board time,
   win-debug-scalar DX12); the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002 and 1c6a0ed2 (MSVC, ARM64,
   ASan, TSan and win-tidy on the new cases).
2. Rotation (next batch): the startup chain's item 4. BBR (one in three, a new oracle each time): Startup at or under
   225 KB on the replay with its rate floor and the 25/60 shape at 94%, then the real rows 5 of 5, the 180 interop
   rows twice, and the bound lifted.
3. Bulk gap: the arm's second cut inside one episode (turns 317 and 325), then the 60 Hz rows' and the jittered
   1 MiB row's extra drops against the control. Then land the step with its unit cases (a read past the share, a
   blocked update under it, a window the step does not divide, RTT 0, the division never reached at window 0) and
   `fuzz_quic_stream`. Then the written rule's asking row, `lowered >= 2`, SCReAM and the held writer.
4. Carried: the jittered-host gap (it closes with the step); the dark path's 1.43 s to clear; the client's system time
   per call; the unbounded shape; a second 1 MiB run; the lossy netem and split rows; the 200 ms row's asks and room
   arm; SCReAM's seed 2; the `WSAPoll` tail; timer cost and wake latency; the tail drop's undo; ACK_FREQUENCY on by
   default; macOS waits; a coarse host's fair share; single-datagram loss.
