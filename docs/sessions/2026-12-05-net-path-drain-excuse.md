# 2026-12-05: NET-PATH, the byte-paced step's extra episodes are losses the train drain judgment excuses

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two, item 2 of the
[flight-in-use note](2026-12-05-net-path-flight-in-use-cut.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47510340585 has no failed job (7 running); 47514834890 queued; 47519481207 pending.

**Trace** (`arms/2026-12-05-drain-excuse-clause-trace.diff`; `teach_train` prints the clause excusing each loss;
`CRD_FIU`/`CRD_NODRAIN` switch the flight-in-use cut on and the drain clause off for every policy version). The
step's jittered 1 MiB episodes at 1094 and 1185 ms open on the `drained` clause, inside the drain rounds of a
proven cap growth (129,536 to 259,072; then 132,480 to 133,952, one datagram); at 60 Hz, 2100 ms (259,072 to
376,832) and 3450 ms (220,800 to 222,272). The taught period then excuses everything sent since the probe began,
18 to 22 ms earlier (117 ms at 60 Hz: 125 losses to 2166 ms). No reduction follows, the credit-held flight (831 to
958 KB over a 774 KB path) stays, a 5-turn credit stall drains it, and it creeps back. Only 1278 ms reads
`congestion`; its stall and a 4-turn ramp of about 60 KB a turn are the second half's loss. Whole transfer: 0.6%
(327.6 against 329.6 ms). Control: with a 4x window the 1 ms host drops 199 (2 reductions), the 50 us host 211 (3).

| executor row (MB/s / drops / reductions) | HEAD | step | HEAD + FIU + no drain | step + FIU + no drain |
| --- | --- | --- | --- | --- |
| 1 ms 1 MiB CUBIC exact | 119.7/128/0 | 116.2/192/3 | 119.8/128/1 | 120.1/96/1 |
| 1 ms 1 MiB jittered | 118.8/53/0 | 112.8/82/1 | 120.0/52/1 | 120.4/46/1 |
| 60 Hz exact, served, served jittered: drops | 218, 213, 172 | 208, 389, 379 | 8, 8, 1 | 8, 93, 90 |
| same, MB/s | 11.9, 11.8, 12.0 | 11.8, 11.8, 11.6 | 12.0, 11.9, 12.0 | 11.9, 11.9, 11.8 |

At 60 Hz neither alone does it: on HEAD FIU alone drops 101, 103, 97, no drain alone 102, 141, 182 (first slow start
8, 8, 1). The step with no drain alone: 1 ms 120.1/190/3 and 119.7/113/3; 60 Hz 127, 121, 317.
**Full `[net]` (release, 1085 cases):** the step alone passes every case. No drain fails 65 assertions in 4 cases,
valid as measured (version 7 keeps no trains): the drain pins (`test_congestion` 529 to 556, 675 to 685), the deep
queues' version 8 gain over 7 (1837, 6 of 10 rows), version 8 at 1 ms reaching 7's exact timers (1851), and the
executor's jittered at most exact (177 against 171 drops). With FIU: 88 in 14, with the step 89 in 15 (adds the PMTU
one-end fall, 1114); FIU's version comparisons (1847's 80 and 90 Mbit/s rows) need a version-gated run to count.
**Held.** Proposed, unmeasured: a loss is the probe's only while the queue standing under the train (round minimum
RTT less the minimum) is under the train's own queueing (its bytes at the delivery rate); a queue standing above
that could not overflow from the train alone. 60 Hz RTT samples carry host-turn delay, which must come off first.

## Next

1. CI: 47510340585's running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar
   DX12); 47519481207; the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002 and 1c6a0ed2 (MSVC, ARM64, ASan,
   TSan, win-tidy).
2. Rotation (next batch): BBR (one in three, a new oracle; targets in the flight-in-use note's Next 3) or
   ACK_FREQUENCY on by default; macOS waits, a coarse host's fair share, single-datagram loss; the turn-drain chain's
   items as listed in the flight-in-use note's Next 3.
3. Bulk gap: the discriminator, version-gated with FIU (version 8 then passes 1837 and 1851 by construction; the
   oracle is those rows and the executor at the new version), against the flight-in-use reds (the 20 ms Flow row by
   path, PMTU fall, one-end fall, canary) and the cause of the 4-turn ramp after a stall. Then land it with the step,
   their unit cases (the step's five: [step-trace note](2026-12-05-net-path-step-credit-brake.md), Next 3) and
   `fuzz_quic_stream`; then the asking row, `lowered >= 2`, SCReAM and the held writer.
4. Carried: the jittered-host gap; the dark path's 1.43 s to clear; the client's system time per call; the unbounded
   shape; a second 1 MiB run; lossy netem and split rows; the 200 ms row's asks and room arm; SCReAM's seed 2; the
   `WSAPoll` tail; timer cost and wake latency; the tail drop's undo.
