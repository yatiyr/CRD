# 2026-12-05: NET-PATH, ACK_FREQUENCY by default: the LEO outages' counts and Prague's step

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY on by default). User decision
on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release
and debug only; no cloud machine. **CI:** nothing to fix: 47548015040 has no failed job, 4 still running.

**Scope, measured.** With `QuicConnectionConfig::ack_frequency` defaulting on, all of crd-net-tests (release): 1,297
of 1,310 cases pass, 5 fail, 8 skip. The 5: Prague's L4S step (seed 0), the acknowledgement frequency case's unasked
arms (they need an explicit off), the LEO 15 s case, the dark path's probe bytes
(`test_quic_connection.cpp:7383`: 2,622 bytes over the probes against 128 each) and the PMTU silence case
(`test_quic_pmtu.cpp:1366`: 3 silences against 1, four seeds).

**The LEO 15 s case, traced (every client datagram's fate, window and flight).** CUBIC sends only as ACKs come, so an
outage takes the queue standing when the outage cuts the ACKs: 34.4 to 36.5 ms of queue at the first outage without
asking, 25.9 to 31.5 ms asking. The difference is what the server holds unacknowledged then: 0 or 1 datagrams
without asking, up to 10 asking (the last ACK reaches the client 5.9 to 11.7 ms before the outage, against 0 to 2.1).
The fall in data taken at the first outage (10, 8, 3, 5 on seeds 0 to 3) is within one datagram of those
held, net of the unasked run's (10, 9, 4, 5). BBR moves the other way:
it paces into the outage up to its window, which is 85,541 bytes without asking and 89,371 to 99,586 asking, so 26 to
33 datagrams are taken an outage against 23 or 24, the queue at each outage 0.1 to 1.1 ms in both arms; why its
window is larger asking is open. CUBIC's fall loses less data; the two floors (`handovers_lost >= 80`,
`handover_losses >= 40`) encoded an ACK every second packet.

**Restated, teeth first.** The fixture counts the outages that took a datagram each way (`Net::outages_taking`)
and the run the outages begun (`LeoRun::outages`). The case now checks two outages, each taking client and server
datagrams, the blind run keeping none, the aware run's schedule covering every client datagram taken
(`after_covered == after_taken`). Teeth: no outage fails all three outage checks (8 each); a schedule guarding
5 ms each side fails coverage (8); no outage on the server's path fails the server check (8). True HEAD and both
ends asking pass; all 1,310 release cases pass at HEAD; the debug lane passes the case and 19 guard CTests.

**Prague's step, traced (every datagram's queue and codepoint, every reduction).** The ACK path does not delay the
cut: each reduction lands on the ACK reporting the cycle's first mark, the 25 ms return after it reaches the server,
in every cycle but three (two asking, the ACK one datagram later at 1,472 us; one unasked, cut by the cycle
before's mark), and near the peak ACKs come every 1,472 us in both. The peak is the creep: after the window
grows a datagram, each ACK sends one datagram that finds 3,040 bytes and the pacer sends the next sooner each pair
(about 100 bytes more queue each). Creeps run 5 to 8 pairs without asking; asking, seed 0 runs 9 and 11 (4,168 bytes)
and seed 2 one of 25 that levels at 3,360. With the cut pinned by the first mark, what varies is when the creep
starts inside that round: about 43 ms after the first mark unasked, about 36 asking (seed 0's peaks); whether that
start moves with the client packets' bytes (the ask's frames) is next.

## Next

1. CI: 47548015040's last jobs and pending 47564611713 (MSVC, ARM64, ASan, TSan, tidy).
2. Bulk gap, batch one of two (the rotation's turn), causes first: the executor's jittered fall (the credit loop at
   the turns); SCReAM's low mode; the asking row's `lowered` and `immediates` checks and why the arm's `off` run is
   high at every offset; mode-robust checks on true HEAD for the asking row, the executor's fits row, the repair row's
   geometry and SCReAM's margin; then the written-ACK arm with fuzz, debug, public-checks, tidy and the boards.
3. Carried bulk gap: the shimmed `Link.check` and netem's coalesced pair; the split link's 0 to 2 reductions; 64 KiB
   server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the 1 MiB credit wait.
4. ACK_FREQUENCY default (next other-item slot): Prague's creep start against the first mark, per cycle, and whether
   it moves with the client packets' bytes; BBR's larger window asking; the dark path's probe bytes; the PMTU
   silences; the explicit off for the frequency case; the grid's `ack_every` arm; a `--ack-frequency` board round;
   the CPU clause at msquic's ACK rate.
5. Startup chain (its rotation slot): the jittered 1 ms row's lesson under half a quantum, a loopback-safe lesson,
   version 12's mislabel; the fixture's in-phase tie; RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms keeping 0
   reductions on 876 drops; the jittered 1 ms estimator; the 500 us jittered row; a cap one datagram short halving
   60 Hz; 750 us 119.33.
