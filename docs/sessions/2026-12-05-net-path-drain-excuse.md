# 2026-12-05: NET-PATH, the byte-paced step's extra episodes are losses the train drain judgment excuses

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two, item 2 of the
[flight-in-use note](2026-12-05-net-path-flight-in-use-cut.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47510340585 has no failed job (8 running); 47514834890 queued; 47519481207 pending.

**Trace** (`arms/2026-12-05-drain-excuse-clause-trace.diff`: `teach_train` prints the clause that excuses each loss;
`CRD_FIU` and `CRD_NODRAIN` switch the flight-in-use cut and the drain clause off HEAD for every policy version).
On the step's jittered 1 MiB row the loss episodes at 1094 and 1185 ms open with the `drained` clause: a one-datagram
cap growth (132,480 to 133,952) was proven and its two drain rounds were running. The taught period then covers
everything sent since the probe began, 18 to 22 ms earlier (117 ms at 60 Hz, 2100 to 2166 ms: 125 losses). There was
no reduction, the credit-held flight (831 to 958 KB over a 774 KB path) stayed, a 5-turn credit stall drained it, and
it crept back. Only the third episode (1278 ms) reads `congestion`. Its stall and a 4-turn ramp of about 60 KB a turn
from a dry flight are the second half's loss. Over the whole transfer the step costs 0.6% (327.6
against 329.6 ms), not 5%. Control: with a 4x window, the 1 ms host drops 199 with 2 reductions against the 50 us
host's 211 with 3, so the credit-free drops are slow-start overshoot on any host.

**Arms** (executor case; MB/s over the second half / drops / reductions; 60 Hz: exact, served, served jittered):

| row | HEAD | step | HEAD + FIU + no drain | step + FIU + no drain | step + no drain |
| --- | --- | --- | --- | --- | --- |
| 1 ms 1 MiB CUBIC exact | 119.7/128/0 | 116.2/192/3 | 119.8/128/1 | 120.1/96/1 | 120.1/190/3 |
| 1 ms 1 MiB jittered | 118.8/53/0 | 112.8/82/1 | 120.0/52/1 | 120.4/46/1 | 119.7/113/3 |
| 60 Hz drops | 218, 213, 172 | 208, 389, 379 | 8, 8, 1 | 8, 93, 90 | |
| 60 Hz MB/s | 11.9, 11.8, 12.0 | 11.8, 11.8, 11.6 | 12.0, 11.9, 12.0 | 11.9, 11.9, 11.8 | |

**Full `[net]` (release, 1085 cases):** the step alone passes every case. No drain: 65 assertions fail in 4 cases:
the drain pins (`test_congestion` 529 to 556 and 675 to 685), version 8's gain over 7 on the coarse rows (1837 six
times, 1851), and the executor's jittered-at-most-exact (177 against 171 drops). FIU and no drain: 88 in 14 (adds
the flight-in-use note's reds). With the step: 89 in 15 (adds the PMTU one-end fall, 1114). The arms switched every
policy version, so the version 7 and 8 comparisons need a version-gated re-run before they count.
**Held:** the drain clause carries version 8's gain, so it cannot simply go. It needs a discriminator. A queue
standing above the train's own queueing time (the round minimum RTT less the minimum, against the train's bytes at
the delivery rate) cannot be emptied by the train alone. A loss there is congestion; elsewhere it stays the probe's.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar
   DX12); 47519481207; the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002 and 1c6a0ed2 (MSVC, ARM64, ASan,
   TSan, win-tidy).
2. Rotation (next batch): BBR (one in three, a new oracle; targets as in the flight-in-use note) or ACK_FREQUENCY on
   by default; then macOS waits, a coarse host's fair share, single-datagram loss. The turn-drain chain's items stay.
3. Bulk gap: the standing-queue discriminator for the drain clause, version-gated with FIU, measured against 1837 and
   1851 and the flight-in-use reds (the 20 ms Flow row by path, the PMTU fall, one-end fall and canary). Then land it
   with the step, their unit cases and `fuzz_quic_stream`; then the asking row, `lowered >= 2`, SCReAM, held writer.
4. Carried: the jittered-host gap; the dark path's 1.43 s to clear; the client's system time per call; the unbounded
   shape; a second 1 MiB run; the lossy netem and split rows; the 200 ms row's asks and room arm; SCReAM's seed 2;
   the `WSAPoll` tail; timer cost and wake latency; the tail drop's undo.
