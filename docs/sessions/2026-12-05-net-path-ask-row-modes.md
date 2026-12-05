# 2026-12-05: NET-PATH, the 100 ms asking run is bimodal on HEAD; no information effect is separable

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two (the
[written-ACK reds note](2026-12-05-net-path-written-ack-reds.md)'s Next 2). User decision on record (2026-11-01):
"I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:**
nothing to fix: 47548015040 (25c695d6) has no failed job and 8 still running.

**This withdraws that note's one non-packing claim.** Its padding control's 100 ms asking run (`on`, 10 Mbit/s,
both ends asking) read 1,041,529 against HEAD's 1,064,462, called an information effect. That is unproven:
1. **Trace, HEAD against the control at 64/64.** Every server state field (SRTT, bytes in flight, PTO count, ask
   and threshold) agrees with HEAD's until the client's own packets diverge at the first credit edge. Before that
   only the server's ACK datagrams differ, a byte longer from datagram 1,825 on, because its ranges retire later.
   At 3.4411 s HEAD sends 1,435 bytes and the control 1,472 then 710: 747 bytes more beyond the stream for the same
   2,097,152-byte credit. Drops are the same (34) up to there; after it the burst's holes fall elsewhere. The client
   then waits 364 ms on credit (4.067 to 4.431 s): the suite's stream window is a fixed 1 MiB (`Windows`, first =
   most), and the holes are repaired behind a 400 ms queue. HEAD's gaps from 3.9 to 4.7 s are at most 65 ms. The
   control ends 173 ms later.
2. **True HEAD, one knob at a time.** One-way delay 99.98 to 100.05 ms moves `on` from 1,064,494 to 1,063,896 and
   `off` from 1,059,599 to 1,059,477 (under 0.1%). Moving the drop-tail buffer by bytes splits `on` into two modes,
   low at 4 of 8 offsets: 1,041,484 to 1,042,083 at -736, -300, -100 and +736 bytes, and 1,063,964 to 1,064,640 at
   -1,472, +100, +300 and +1,472. `off` flips too: 1,036,605 at +1,472, and 1,058,964 to 1,060,033 elsewhere. The
   whole test case passes at all 8 offsets (on/off 98.25 to 102.70%).
3. **The control and the arm over the same offsets.** The control at 64/64 is low at 8 of 8 offsets and passes.
   Its share of high runs moves with its padding by 1/64 steps: 3, 0, 0 and 5 of 8 at 60, 64, 68 and 72; at 72
   the case fails at every offset. Packing at under a byte a packet picks the mode, so this resolution cannot
   separate an information effect. The arm fails `lowered >= 2` at 8 of 8 offsets. It also fails the 98% check at
   5 of 8 (97.64 to 97.80%), because its own `off` run is high at every offset (1,072,386 to 1,073,678, HEAD's
   1,036,605 to 1,060,033) while its `on` run sits at 1,048,353 to 1,049,141 there. The arm's measured 98% fails
   in the earlier sweep are 97.76% at padding 0 and 97.88% at padding 8. The `lowered` and `immediates` checks are
   not explained by this batch.

**Decision.** The arm stays held, and no fixture or threshold changed. Before it can land, each knife-edge row needs
a mode-robust measurement proven on a true HEAD build: the same set of offsets for both runs, checks never loosened.
That covers this row (shown bimodal here), the executor's fits row (its delay cliff), the repair row's geometry and
SCReAM's bimodal margin. The 364 ms credit wait comes from the fixed 1 MiB window on a path whose repairs wait behind
a 400 ms queue; it ties to the row's "stream receive window tuned to the path" item.

Scratch (not landed): the trace and both knobs are in
`~/cerid-track-c-build/arms/2026-12-05-ask-row-trace-and-knobs.diff`. The exes: `x-aqh` is HEAD at 10eca762's
engine, `x-aqc` the control, `x-aqd` HEAD with the delay knob, `x-aqb` HEAD with the buffer knob and `x-aqk` the
control with it. The mirror is back at HEAD; the release tree still holds the last scratch build, so it is rebuilt
before any board number.

## Next

1. CI: 47548015040's last jobs (MSVC, ARM64, ASan, TSan, tidy; the SCReAM/GCC handover time).
2. Rotation, other item (now due): ACK_FREQUENCY on by default (CUBIC's LEO data, Prague trajectory 0, explicit off,
   `ack_every`, the `--ack-frequency` round, the CPU clause, the split link's 262 against 19 ACK datagrams a MiB);
   then share remedies, BBR (one in three), Windows and macOS waits.
3. Bulk gap, next turn, causes first: the executor's jittered fall (the credit loop at the turns); SCReAM's low mode
   (the event the blind run's 52 KB skips); the asking row's `lowered` (8 of 8 offsets on the arm) and `immediates`
   checks; why the arm's `off` run is high at every offset. Then mode-robust checks proven on true HEAD for the asking
   row (on and off over the same buffer offsets), the executor's fits row, the repair row's geometry (its teeth
   shown) and SCReAM's margin. Then the arm with the merged model's fuzz build, debug, public-checks, tidy, the split
   link and loopback boards; the flag deleted; a lost-report case only the ride repairs.
4. Carried bulk gap: the shimmed run's `Link.check` (and netem's coalesced pair); the split link's 0 to 2 reductions;
   64 KiB server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the 1 MiB credit wait.
5. Startup chain (rotation, after item 2): the jittered 1 ms row's lesson under half a quantum, a loopback-safe
   lesson, version 12's mislabel; the fixture's in-phase tie; RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms
   keeping 0 reductions on 876 drops; the jittered 1 ms estimator; the 500 us jittered row; why a cap one datagram
   short halves 60 Hz; 750 us 119.33.
