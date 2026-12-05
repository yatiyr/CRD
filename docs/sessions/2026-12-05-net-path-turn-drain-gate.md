# 2026-12-05: NET-PATH, the turn-drain lesson's three reds traced to their causes, arm held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch (item 4 of the
[turn-drain note](2026-12-05-net-path-turn-drain-lesson.md)). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47510340585 has no failed job (13 running); 47514834890 is queued; 47516126436 is pending.

**Arms** (one binary, chosen by environment, on arm d of the turn-drain note; saved as
`~/cerid-track-c-build/arms/2026-12-05-v12-drain-gate-floor-variants.diff`). Rows: MB/s and drops.

| arm | 750 us | 1 ms jit. | 60 Hz | 60 Hz served jit. | 500 us jit. | datagrams / stream (NewReno) |
| --- | --- | --- | --- | --- | --- | --- |
| version 11 | 119.99, 544 | 118.82, 53 | 11.90, 218 | 11.97, 172 | 119.80, 239 | (HEAD 112.3 / 113.9) |
| d | 120.84, 0 | 118.82, 53 | 12.01, 0 | 8.48, 0 | 120.40, 73 | 114.2 / 120.6 |
| d + gate (round min a half turn over base) | 120.84, 0 | 118.82, 53 | 12.01, 0 | 11.89, 44 | 119.52, 165 | 114.2 / 120.6 |
| d + gate + drain rounded down | 119.33, 0 | 118.82, 53 | 6.33, 0 | 11.99, 1 | 120.10, 257 | 120.9 / 120.7 |
| d + full-turn gate + window-mean rate | 120.62, 0 | 99.35, 0 | 6.39, 0 | 9.77, 1 | 119.80, 239 | 112.3 / 120.6 |

**One defect behind two reds (measured): the largest per-turn rate reads above the link.** On the jittered 1 ms host
it reads 239.6 MB/s on the 125 MB/s link (mean gap 1.51 ms), so the drain (362 KB) stays above the 259 KB probe and
the lesson never fires; bunched ACK turns are the inferred cause, not traced. On the datagram row it reads 125,970
bytes a turn (102 datagrams of 1,235) on a 125,000-byte turn; the cap allows that train under either rounding, so it
outruns the link by 970 bytes a turn until 28 losses and 3 reductions. Rounding down (one datagram fewer) only masks
it. **Served jittered 60 Hz (inferred, not traced):** the lesson fires with no queue; the gate restores the row.
**The gate is unreliable:** it compares the round minimum with `rtt.min_ns` (109 us on the 1 ms row, 2.1 ms at
60 Hz), so a host turning slower than its path RTT reads every round as standing (60 Hz: 33.3 ms). Rounding down then
fires on the idle 60 Hz link (129,535 floors to 128,064, one datagram under the 129,536 train) and halves its rate.
The full 1,085-case `[net]` run under that arm fails the jittered-drops check (53 against 0) and both 60 Hz rates.
**Held** (gate: every case passes, no version 11 row 2% slower or with more drops, 750/500 us first slow start at or
under the 50 us host's 194), after two estimator builds and the rounding check; release lane only.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12);
   the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 (MSVC, ARM64, ASan, TSan, win-tidy).
2. This chain: trace the served row first; a turn-quantised base (least round minimum since turns were measured) for
   the gate; an unbiased per-turn drain (not the largest); then 7.8's rule with the 2196 `Flow` row, and b without it.
   Untraced here: the 500 us jittered row under the gate (165 drops; 257, first 125, rounded down; d 73, first 22), why
   a cap one datagram short halves 60 Hz, rounding down's 750 us 119.33.
3. Rotation after: BBR (one in three, a new oracle; the step-trace note's item 2 targets: Startup at or under 225 KB
   on the replay with its floor and the 25/60 shape at 94%, real rows 5 of 5, 180 interop rows twice, bound lifted);
   ACK_FREQUENCY on by default; macOS waits; a coarse host's fair share; single-datagram loss.
4. Bulk gap (next two batches): the [step-trace note](2026-12-05-net-path-step-credit-brake.md)'s items 3 and 4, whole.
