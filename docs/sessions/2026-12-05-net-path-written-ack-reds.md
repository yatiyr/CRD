# 2026-12-05: NET-PATH, the written-ACK arm's four reds are packing effects; one asking run is not

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Correction (later the same day): the 100 ms asking run's -2.2% below is not shown to be an information effect: HEAD is
bimodal there; see [the asking row's modes](2026-12-05-net-path-ask-row-modes.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the
[split link note](2026-12-05-net-path-split-link-acks.md)'s item 3). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to
fix: 47548015040 (25c695d6) has no failed job and 11 still running.

**The control (scratch, not landed).** The arm changes two things at once: when the server learns of the client's
receipt, and 61 bytes more stream in each client packet. The control keeps the arm's rule but writes PADDING of the size
HEAD's ACK frame would have had wherever HEAD writes one and the arm does not (a copy of the tracker, so nothing
settles; `CRD_PAD=n` pads n/64 of it). At 64/64 every check of the four cases passes, and the numbers read as HEAD's:
executor 105,328,547 against 105,327,433, repair row 1,198,235 both, SCReAM 2,172,127 and 2,247,172 against 2,172,511
and 2,247,830, the asking rows within 0.3% but one: **the 100 ms asking run (both ends asking) reads 1,041,529 against
HEAD's 1,064,462, -2.2%**, an information effect its check misses only because the plain run did not move. Every other
red is a packing effect of the fuller packets. "HEAD's sizes" below is the control at 64/64, not a HEAD build.

**Each red against the padding (n/64 of HEAD's frame; above 64 the packets are less full than HEAD's):**
1. Executor, window that fits: a cliff. One-way delay swept 0.94 to 1.08 ms: exact moves 98 to 121 MB/s inside
   +-40 us, and at HEAD's sizes jittered/exact is 88.5% at 0.98 ms (fails 90%); the row sits on the edge by design
   (the window is what the 1 ms path holds). The cliff explains the exact row's rise, not the jittered row's fall:
   that falls monotonically with fuller packets (100.56, 100.53, 100.22, 100.18, 99.01 and 98.98 MB/s at 64, 48,
   40, 24, 16 and 0), every second-half turn is credit-bound, the half takes 169 turns against 166 with 4% fewer wire
   bytes in flight, and the measured host turn flips between 955,737 and 965,921 ns as the rate steps. Over the
   eight delays the arm's jittered mean is 103.87 against 104.02 MB/s at HEAD's sizes (-0.14%; per delay -1.6% to
   +0.8%).
2. Asking, 10 Mbit/s and 100 ms: `lowered >= 2` fails at every padding but 64 and 66, and at 72, 80 and 96 too: a
   knife edge on both sides. The 98% goodput check fails at 0 and 8 (1,048,988 against the plain run's 1,073,031 at
   0), and `asked->immediates >= 1` fails at 40.
3. Send-buffer repair: no overflow at 0 (threshold 31, 1 IMMEDIATE_ACK); from 16 up it passes (overflows 1 to 9).
   Fuller packets keep the 128 KiB buffer inside the 128 KiB queue: the scenario needs a re-authored geometry.
4. SCReAM handover margin is bimodal, 70 to 76 KB or 11.1 to 11.9 KB a seed. Below 64 two of four seeds land low (0
   and 1 at 0; 0 and 2 at 16; 0 and 3 at 32; 1 and 3 at 48 and 56), none from 64 up; low is the blind run gaining
   about 52 KB (2,224,922 against 2,172,511). At 48 one seed also fails `aware.elapsed_ns < blind.elapsed_ns`. GCC
   keeps 469 to 539 KB everywhere.

The scratch diff (arm, control, the census prints) is
`~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v2-padding-control.diff`; HEAD's exe was the release tree's
build of 03f71ca0 (mirror clean), and the tree now holds the scratch arm. The arm stays held.

## Next

1. CI: 47548015040's last jobs (MSVC, ARM64, ASan, TSan, tidy; the SCReAM/GCC handover time).
2. Bulk gap, batch two, causes before any fixture change: the 100 ms asking run's -2.2% under the control (its
   first divergence from HEAD); the executor's jittered fall (the credit loop at the turns); SCReAM's low mode (the
   event the blind run's 52 KB skips). Then, with no threshold touched and each cliff confirmed on a true HEAD build
   with only the delay knob: the executor's fits row, the asking row's `lowered` and 98% checks, the repair row's
   geometry (its teeth shown). Then the merged model's fuzz build, debug, public-checks, tidy, the split link and
   loopback boards; the flag deleted; a lost-report case only the ride repairs. Rebuild the release tree at HEAD first.
3. Carried bulk gap: the shimmed run's `Link.check` (and netem's coalesced pair); the split link's 0 to 2 reductions;
   64 KiB server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the asking row.
4. Startup chain (rotation): the jittered 1 ms row's lesson under half a quantum, a loopback-safe lesson, version
   12's mislabel; the fixture's in-phase tie; RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms keeping 0 reductions
   on 876 drops; the jittered 1 ms estimator; the 500 us jittered row; why a cap one datagram short halves 60 Hz;
   750 us 119.33.
5. Rotation, other item: ACK_FREQUENCY on by default (CUBIC's LEO data, Prague trajectory 0, explicit off,
   `ack_every`, the `--ack-frequency` round, the CPU clause, the split link's 262 against 19 ACK datagrams a MiB);
   then share remedies, BBR (one in three), Windows and macOS waits.
