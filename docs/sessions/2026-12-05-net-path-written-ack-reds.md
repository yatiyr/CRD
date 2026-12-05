# 2026-12-05: NET-PATH, the written-ACK arm's four reds are packing effects, none a cost of the rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the
[split link note](2026-12-05-net-path-split-link-acks.md)'s item 3). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to
fix: 47548015040 (25c695d6) has no failed job and 11 still running.

**The control (scratch, not landed).** The arm changes two things at once: when the server learns of the client's
receipt, and 61 bytes more stream in each client packet. The control keeps the arm's rule but writes PADDING of the size
HEAD's ACK frame would have had wherever HEAD writes one and the arm does not (a copy of the tracker, so nothing
settles; `CRD_PAD=n` pads n/64 of it). At 64/64 every red reads as HEAD's within 0.002% (executor 105,328,547 against
105,327,433; repair row 1,198,235 both). **So all four reds are packing effects; the information change costs nothing.**

**Each red against the padding (n/64 of HEAD's frame; 64 is HEAD's sizes, above 64 HEAD made less full):**
1. Executor, window that fits: a cliff. One-way delay swept 0.94 to 1.08 ms: exact moves 98 to 121 MB/s inside
   +-40 us, and HEAD's own jittered/exact is 88.5% at 0.98 ms (fails 90%); the row sits on the edge by design (the
   window is what the 1 ms path holds) and fuller packets move it along. Over the eight delays the arm's jittered mean
   is 103.87 against HEAD's 104.02 MB/s (-0.14%; per delay -1.6% to +0.8%), exact 108.64 against 107.49.
2. Asking, 10 Mbit/s and 100 ms: `lowered >= 2` fails at every padding but 64 and 66, on HEAD made less full too (72,
   80, 96): a knife edge on both sides. Its 98% goodput check fails only at 0 and 8.
3. Send-buffer repair: no overflow at 0 (threshold 31, 1 IMMEDIATE_ACK); from 16 up it passes (overflows 1 to 9).
   Fuller packets keep the 128 KiB buffer inside the 128 KiB queue: the scenario needs a re-authored geometry.
4. SCReAM handover margin is bimodal, 70 to 76 KB or 11.1 to 11.9 KB a seed. Below 64 two of four seeds land low (0
   and 1 at 0; 0 and 2 at 16; 0 and 3 at 32; 1 and 3 at 48 and 56), none from 64 up; low is the blind run gaining
   about 52 KB (2,224,922 against 2,172,511). GCC keeps 469 to 539 KB everywhere.

The scratch diff (arm, control, the census prints) is
`~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v2-padding-control.diff`. The arm stays held: the reds are
characterised but not closed.

## Next

1. CI: 47548015040's last jobs (MSVC, ARM64, ASan, TSan, tidy; the SCReAM/GCC handover time).
2. Bulk gap, batch two: close the reds without touching a threshold. The executor row's jittered check averaged
   over a delay neighbourhood (or moved off the cliff), the asking row's `lowered` count off its knife edge, the
   repair row's geometry so it overflows again (its teeth shown), and the cause of SCReAM's low mode (which event
   the blind run's 52 KB skips). Then the fuzz build of the merged model, debug, public-checks, tidy, the split link
   and loopback boards; the flag deleted; a lost-report case only the ride repairs.
3. Carried bulk gap: the shimmed run's `Link.check` (and netem's coalesced pair); the split link's 0 to 2 reductions;
   64 KiB server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the asking row.
4. Startup chain (rotation): the jittered 1 ms row's lesson under half a quantum, a loopback-safe lesson, version
   12's mislabel; the fixture's in-phase tie; RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms; the 500 us jittered
   row; the 60 Hz short cap; 750 us 119.33.
5. Rotation, other item: ACK_FREQUENCY on by default (its listed clauses); share remedies, BBR (one in three),
   Windows and macOS waits.
