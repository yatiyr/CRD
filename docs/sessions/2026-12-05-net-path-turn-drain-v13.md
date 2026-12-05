# 2026-12-05: NET-PATH, the turn drain's pair red is version 12's artefact; version 13 held on the boards' CPU

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[standing-turn-drain note](2026-12-05-net-path-standing-turn-drain.md)'s item 4). User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, debug,
public-checks and clang-fuzz; no cloud machine; no engine change. **CI:** nothing to fix: 47526852816 (8a4e2dc2)
passed; 47548015040 (25c695d6, the first holding 1f488206 onward) is running.

**The pair's red was version 12's artefact (traced).** Beside an in-phase 1 ms flow (20 ms path, 256 KiB queue)
version 12's 97.4% came from its dominant flow reading all five loss episodes as probe drains: 0 reductions on 99 drops
while the other flow took 74 and 1.1% of the bytes. Arm P judges them as congestion; its 10 s 81.1% is one cut from
3.17 to 1.59 MB near 3.6 s and then linear growth. Over 120 s: version 12 99.7% use (other flow 0.3%), P 97.8% (4.0%);
the exact-timer pair 85.4%. CUBIC's in-phase flow keeps 0 reductions on 6 drops under P, each a train past the proven
length (a probe by the rule). The starvation itself (93 to 99% for the earlier flow) is the fixture's tie to the
earlier flow. **Own-share pin:** 2 ms hosts never teach; every 2 ms row (offset, in-phase, mixed, late joiner) is
byte-identical to version 12, and the 1 ms late joiner is level or fairer (20 ms NewReno: 67.5% against 69.3%).

**Version 13, built and held.** P as `TurnDrain` (the mean bytes the ACK frames of 8 standing turns acknowledge: the
bytes over the gaps times the mean gap), 48 bytes, with the window controller's flags packed so CUBIC's controller
stays under a third of the slot (unpacked it failed the path-control check, 2,376 bytes against 2,240). Its executor
rows equal P's to the byte. Single flows, 1 Gbit/s, 256 KiB, 4 s (12 / 13): 1 ms host over 2 ms NewReno 115.4 / 123.7
MB/s, 9 / 1 reductions; 750 us 418 / 406 drops, 8 / 2 reductions; 500 us and 2 ms identical. A new case (152
assertions; the lesson off fails 19, the relabel off 3), release `~[.]` 1,303 cases, debug `[net]` 1,080, `[.netns]`,
19 guards, `fuzz_congestion` 300 s (469,392 runs), ngtcp2, picoquic and msquic interop and tidy all passed.
**Why held:** the sender's MiB per CPU-second fell on two runs (64 KiB loopback 453 / 466 and 466 / 491; netem 4 MiB
105 / 110 and 114 / 118 against version 12), and 447 / 463 and 109 / 111 against a same-source control without the
bookkeeping, while that control read 445 / 451 against version 12. The gap is mostly system time (64 KiB client 468 /
400 us a MiB at equal datagrams a send; netem 1,663 / 711 with 18.9 / 30.6 datagrams a send message). Gating the
bookkeeping to coarse hosts moved the jittered 1 ms row to 16 drops and 1 reduction (exact host: 0). Arms in
`~/cerid-track-c-build/arms/`: `2026-12-05-v13-turn-drain-commit-11f09128.patch` and
`2026-12-05-v13-coarse-gate-and-harness-on-11f09128.diff`.

## Next

1. CI: 47548015040 (25c695d6: 1f488206 onward; MSVC, ARM64, ASan, TSan, tidy).
2. Version 13's sender CPU (next batch): a board option for the interface version, a same-binary 12 against 13 pair
   with the arms' slots swapped once; a sender profile for `on_acked`'s share (the 3% rule); whether the lesson fires
   on loopback hosts coarse at the rate (caps 86,848 and 89,792); then land it with version 12's mislabel fixed.
3. Bulk gap (two batches): the written-ACK arm's four reds; a lost-report case only the ride repairs; the flag deleted;
   the fuzz build; the shimmed run's `Link.check`; the split link's 0 to 2 reductions; 64 KiB server sleeps; the
   622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); drain-excuse Next
   4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the asking row.
4. Rotation, other item: ACK_FREQUENCY on by default (CUBIC's LEO data, Prague trajectory 0, explicit off,
   `ack_every`, `--ack-frequency` round, the CPU clause, the split link's 262 against 19 ACK datagrams a MiB); then
   share remedies, BBR (one in three), Windows and macOS waits.
5. This chain: the fixture's in-phase tie; the window left above the cap's flight (RFC 9002 7.8, the 2196 `Flow` row);
   750 us over 20 ms keeps 0 reductions on 876 drops; the jittered 1 ms estimator (53 drops to 0 under P); the 500 us
   jittered row; why a cap one datagram short halves 60 Hz; 750 us 119.33. Closed: the send-gap turn (P's mean is the
   ACK gap's), the guarded return (the pair needs none), the unit draft (written, in the patch).
