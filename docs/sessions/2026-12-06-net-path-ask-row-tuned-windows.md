# 2026-12-06: NET-PATH, the asking row's modes were credit; the case tunes its windows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the
[ACK default note](2026-12-05-net-path-ack-default-outages.md)'s Next 2). User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug; no cloud machine.
**CI:** nothing to fix: 47548015040 has no failed job, 4 still running.

**Cause of the bimodal 100 ms asking run: the fixed 1 MiB stream window.** With windows tuned from 1 MiB to 16 MiB
(send buffer likewise, connection 32 MiB) true HEAD has one mode at all nine drop-tail offsets (-1,472 to +1,472
bytes): asking 1,074,528 to 1,075,825 B/s, without 1,071,542 to 1,071,613 (100.27 to 100.40%). Windows of 16 MiB
from the start are not used: they raise the 100 ms asking run's ACKs from 716 to 787 and fail its quarter check.

**`lowered` counted end states.** Each run's server threshold, traced on HEAD: the 4 ms lost run went 7 to 3 for 54
datagrams and back, uncounted; with tuned windows the 50 ms lost run rises from 3 back to 15 and the old count fell
to 1. A run now counts when its server held less than its peak while the client sent: 4 ms `on` 31 to 15, 50 ms
lost 7 to 3 twice, 100 ms lost 3 to 1 (215 datagrams at every offset), and the 4 ms lost dip, which is not counted
on (the written-ACK arm skips it). `CHECK(lowered >= 3U)`, up from 2.

**Teeth (release).** A client that takes a lowered threshold when it sends the ask fails `threshold_covered` in
exactly the four lowering runs. An ask that ignores the queue (`quic_ack_request` without its queued bound) fails
the 98% check (1,347,366 against the plain run's 1,459,029, 92.3%) and the count (1). Release and debug pass the
case; the 19 guard CTests pass.

**The written-ACK arm against the restated case.** Its -2.2% is gone: `on` 1,082,098 against `off` 1,082,064
(HEAD 1,074,536 and 1,071,594), so asking costs nothing under the arm and both runs gain about 1%. Its reds now: the
executor's jittered row (`jittered.rate * 10 >= exact.rate * 9`, two failures), the send-buffer repair row (no
overflow, no lowering, 1 IMMEDIATE_ACK of 3) and SCReAM's handover margin (`aware.after_bytes`, two seeds, short
by about 19.8 KB). The arm stays held on those three.

## Next

1. CI: 47548015040's last 4 jobs and pending 47567190819 (MSVC, ARM64, ASan, TSan, tidy).
2. Bulk gap, batch two, causes first: the executor's jittered fall (the credit loop at the turns, row windows
   by design); the repair row's geometry (teeth shown); SCReAM's low mode (the event the blind run's 52 KB skips).
   Then the arm with fuzz, debug, public-checks, tidy, the split link and loopback boards; the flag deleted; a
   lost-report case only the ride repairs. `immediates` at padding 40 (control) stays listed.
3. Carried bulk gap: the shimmed `Link.check` and netem's coalesced pair; the split link's 0 to 2 reductions; 64 KiB
   server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT. (The 1 MiB credit wait
   is closed above: the asking row's cause.)
4. ACK_FREQUENCY default (its slot): Prague's creep start per cycle and the client packets' bytes; BBR's larger
   window asking; the dark path's probe bytes; the PMTU silences; the explicit off; `ack_every`; a
   `--ack-frequency` board round; the CPU clause at msquic's ACK rate.
5. Startup chain (its slot): the jittered 1 ms row's lesson under half a quantum, a loopback-safe lesson, version
   12's mislabel; the fixture's in-phase tie; RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms keeping 0 reductions
   on 876 drops; the jittered 1 ms estimator; the 500 us jittered row; a cap one datagram short halving 60 Hz;
   750 us 119.33.
