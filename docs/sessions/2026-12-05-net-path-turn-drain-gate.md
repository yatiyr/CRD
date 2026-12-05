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
| d + gate (round min a half turn over base) | 120.84, 0 | 118.82, 53 | 12.01, 0 | 11.89, 44 | 119.52, 165 | 112.3 / 120.6 |
| d + gate + drain rounded down | 119.33, 0 | 118.82, 53 | 6.33, 0 | 11.99, 1 | 120.10, 257 | 120.9 / 120.7 |
| d + full-turn gate + window-mean rate | 120.62, 0 | 99.35, 0 | 6.39, 0 | 9.77, 1 | 119.80, 239 | 112.3 / 120.6 |

**Causes, each traced.** (1) The served jittered 60 Hz host: the lesson fires with no queue, where a turn's
acknowledgements are only what it sent; the gate fixes the row. (2) The datagram red: the drain is rounded up to
whole largest datagrams (126,592 bytes), so trains of 1,235-byte datagrams (125,970) outrun the 125,000-byte turn by
970 bytes. The queue fills until 28 losses and 3 reductions; rounding down moves 100.2% of the stream. (3) The
jittered 1 ms host: the largest per-turn rate reads ACK turns that bunch two receiver turns over one gap. It reads
239.6 MB/s on the 125 MB/s link, so the drain (362 KB) stays above the 259 KB probe and the lesson never fires.
The window mean (bytes over summed gaps) is unbiased there (0 drops), but it lags in slow start and ratchets the cap.
**Why the gate cannot carry 2 and 3:** it compares the round minimum with `rtt.min_ns`, 109 us and 2.1 ms from the
exact-timer handshake. A host turning slower than its path RTT reads every round as a standing queue (60 Hz: 33.3 ms
against 2.1). So rounding down fires on the idle 60 Hz link: 7,772,159 B/s x 16.67 ms truncates to 129,535 and floors
to 128,064, one datagram under the 129,536 train. d passes that row only by a round-up tie. The full `[net]` run
under the rounding-down arm fails the executor case's jittered-drops check (53 against 0) and both 60 Hz rate checks
(6.3 MB/s); its 500 us jittered row also drops 257 against version 11's 239.

**Held**, under this batch's gate (all 454 cases, no version 11 row worse by 2%, the 750/500 us first slow start at
or under the 50 us host's 194). It stopped after two estimator builds plus the rounding check.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring case, public-checks board time, win-debug-scalar
   DX12); the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002 and 1c6a0ed2 (MSVC, ARM64, ASan, TSan, win-tidy).
2. This chain next: a turn-quantised base (the least round minimum since the turns were measured) for the gate, then
   rounding down and the window-mean rate under it; then 7.8's rule with the 2196 `Flow` row; b without the rule.
3. Rotation after: the other item (BBR one in three with a new oracle; ACK_FREQUENCY on by default; macOS waits;
   a coarse host's fair share; single-datagram loss).
4. Bulk gap (next two batches), carried whole from the [step-trace note](2026-12-05-net-path-step-credit-brake.md)
   items 3 and 4: the arm's second cut (turns 317 and 325), the 60 Hz and jittered 1 MiB extra drops, landing the
   step with its unit cases and `fuzz_quic_stream`, the written rule's asking row, `lowered >= 2`, SCReAM, the held
   writer, and every carried item there.
