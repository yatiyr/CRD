# 2026-12-05: NET-PATH, ACK_FREQUENCY by default: the LEO outages' counts and Prague's step

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY on by default). User decision
on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release
and debug only; no cloud machine. **CI:** nothing to fix: 47548015040 has no failed job, 4 still running.

**Scope, measured.** With `QuicConnectionConfig::ack_frequency` defaulting on, all of crd-net-tests (release): 1,297
of 1,310 cases pass, 5 fail, 8 skip. The 5: Prague's L4S step (seed 0), the acknowledgement frequency cases' unasked
arms (two cases: they need an explicit off), the LEO 15 s case, the dark path's probe bytes
(`test_quic_connection.cpp:7383`: 2,622 bytes over the probes against 128 each) and the PMTU silence case
(`test_quic_pmtu.cpp:1366`: 3 silences against 1, four seeds).

**The LEO 15 s case, traced (every client datagram's fate, window and flight).** CUBIC sends only as ACKs come, so an
outage takes the queue standing when the outage cuts the ACKs: 34.4 to 36.5 ms of queue at the first outage without
asking, 25.9 to 31.5 ms asking. The difference is what the server holds unacknowledged then: 0 or 1 datagrams
without asking, up to 10 asking (the last ACK reaches the client 5.9 to 11.7 ms before the outage, against 0 to 2.1).
The fall in data taken per outage (10, 8, 3, 5 on seeds 0 to 3) equals those held datagrams. BBR moves the other way:
it paces into the outage up to its window, which is 85,541 bytes without asking and 89,371 to 99,586 asking, so 26 to
33 datagrams are taken an outage against 23 or 24. Neither is a defect: the two floors (`handovers_lost >= 80`,
`handover_losses >= 40`) encoded an ACK every second packet.

**Restated, teeth first.** The fixture counts the outages that took a datagram (`Net::outages_taking`) and the run
the outages begun (`LeoRun::outages`). The case now checks: two outages, both took client datagrams, the blind run
kept none, the aware run's outages each took some and its schedule covered every client datagram taken
(`after_covered == after_taken`). Teeth: no outage fails both outage checks (8 and 8); a schedule guarding 5 ms each
side fails coverage (8). True HEAD and both ends asking pass; all 1,310 release cases pass at HEAD; the debug lane
passes the case.

**Prague's step, traced (every datagram's queue and codepoint, every reduction).** The ACK path does not delay the
cut: the server acknowledges a CE mark at once in both arms, the client reduces at that ACK (mark to cut is the 25 ms
return in every cycle), and near the peak ACKs come every 1,472 us in both. The peak is the creep: after the window
grows a datagram, each ACK sends one datagram that finds 3,040 bytes and the pacer sends the next sooner each pair
(about 100 bytes more queue each). Creeps run 5 to 8 pairs without asking; asking, seed 0 runs 9 and 11 (4,168 bytes)
and seed 2 one of 25 that levels at 3,360. What ends a creep when it does (Prague's round, not the ACK) is next.

## Next

1. CI: 47548015040's last 4 jobs (win-debug, win-release, win-asan, linux-gcc-debug).
2. ACK_FREQUENCY default: why Prague's reduction comes 9 to 25 pairs into a creep asking (its round and alpha update
   in those cycles); the dark path's probe bytes; the PMTU silences; the explicit off for the two cases; the grid's
   `ack_every` arm; a release board round with `--ack-frequency`; the CPU clause; BBR's larger window asking.
3. Carried: the bulk gap's items, the startup chain's, as the last note's Next 3 to 5 listed them.
