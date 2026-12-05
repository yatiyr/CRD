# 2026-12-05: NET-PATH, the split link's gap is two ACK costs; the written-ACK rule held again

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release (`unshare -Urn`); no cloud
machine. **CI:** nothing to fix: 47526852816 has no failed job (3 running); 47544681305 (35ce072c) is pending.

**Cause (traced, temporary counters removed).** The lossless split link (`--netem "rate 1gbit delay 10ms limit
20000"`, both directions through one loopback qdisc): in a 64 MiB transfer the client wrote an ACK frame in 47,493 of
48,997 data packets, 60.8 bytes each, 47,484 of them held by `awaited_unreported` (the server's window updates), so a
1,472-byte datagram carried 1,369.7 stream bytes against msquic's 1,423; a send shim read 48,980 of 49,040 client
datagrams at 1,472 bytes (no runts). The second cost is the server's 262 ACK datagrams a MiB against msquic's 19, which
share the data's direction on this board's single link.

**Measured** (four interleaved rounds, slope from 8 to 64 MiB, wall MiB/s; netem bytes a MiB): HEAD (35ce072c) 101.7
to 105.0, 1,180k to 1,188k; the written-ACK arm 107.2 to 110.4, 1,132k to 1,135k; the arm with both ends asking
(ACK_FREQUENCY) 112.0 to 112.2, 1,114k; msquic 111.8 to 113.3, 1,111k to 1,113k. The gap (103 against 112) is
explained; it closes when the arm lands and the asking default follows.

**The arm, held** (`~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v2.diff`, its fuzz model merged by hand
onto HEAD's, which keeps `eliciting` for its PTO check, and not yet compiled on linux-clang-fuzz). Release `~[.]`:
1,300 pass, 4 fail; the multipath ACK-path case passes now.

1. Executor, window that fits: HEAD exact 105,327,433 B/s, jittered 100,563,007; arm 111,261,953 and 98,979,425
   (jittered must reach 90% of exact).
2. ACK frequency, 10 Mbit/s and 100 ms: HEAD off 1,059,564, asking 1,064,462; arm 1,073,031 and 1,048,988 (98%), and
   one run that lowered its threshold where two are required.
3. Send-buffer repair row: HEAD overflows 2 times with 3 IMMEDIATE_ACKs; the arm 0 times (threshold 31, 1,208,329
   B/s). A 120 KiB queue overflows 10 times with 4 asks but lowers nothing: not the cause.
4. SCReAM over the handover, paired by seed (0, 1): HEAD blind 2,172,511 and 2,172,437 bytes after the spike, aware
   2,247,830 and 2,247,750; arm blind 2,224,922 and 2,224,640 (+2.4%), aware 2,236,359 and 2,236,101 (-0.5%), where
   aware needs 31,250 more than blind. Seeds 2 and 3 and GCC keep their margins.

## Next

1. CI: 47526852816's last jobs and the first run holding 1f488206 through dd6ce9f8 (MSVC, ARM64, ASan, TSan, tidy).
2. Rotation (startup chain): in-phase pair under P, jittered 1 ms estimator, send-gap turn, guarded P, unit draft to
   version 13, RFC 9002 7.8 with 2196 `Flow`, 500 us jittered row, 60 Hz short cap, 750 us 119.33.
3. Bulk gap: the arm's four reds, each to a cause; a lost-report case only the ride repairs; the flag deleted; the
   fuzz build. The first shimmed run failed `Link.check` (49,040 datagrams in 49,039 messages): shim or a coalesced
   pair, to be read. The split link's 0 to 2 reductions; 64 KiB server sleeps; the 622-cycle send; the
   discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); drain-excuse Next 4; the 4-turn ramp;
   single-datagram loss; the served 60 Hz RTT; the asking row.
4. ACK_FREQUENCY default: CUBIC's LEO data, Prague trajectory 0, explicit off, `ack_every`, `--ack-frequency` round,
   the CPU clause, the split link's 262 against 19 ACK datagrams a MiB. Then share remedies, BBR (one in three),
   Windows and macOS waits.
