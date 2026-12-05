# 2026-12-05: NET-PATH, the split link's gap is two ACK costs; the written-ACK rule held again

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release (`unshare -Urn`); no cloud
machine. **CI:** nothing to fix: 47526852816 has no failed job (3 running); 47544681305 (35ce072c) is pending.

**Cause (traced, temporary counters removed).** The lossless split link (`--netem "rate 1gbit delay 10ms limit
20000"`, both directions through one loopback qdisc): in a 64 MiB transfer the client wrote an ACK frame in 47,493 of
48,997 data packets, 60.8 bytes each, every one held by `awaited_unreported` (the server's window updates), so a
1,472-byte datagram carried 1,369.7 stream bytes against msquic's 1,423. A send shim read 48,980 of 49,040 client
datagrams at 1,472 bytes: no runts. The second cost is the receiver's ACK datagrams, 262 a MiB against msquic's 19,
which share the data's direction on this board's single link.

**Measured** (four interleaved rounds, 8 and 64 MiB, wall MiB/s on the slope; netem bytes a MiB at 64 MiB):

| arm | wall | wire bytes a MiB |
|---|---|---|
| HEAD (35ce072c) | 101.7, 103.0, 104.5, 105.0 | 1,180k to 1,188k |
| written-ACK arm v2 | 107.2, 107.5, 109.9, 110.4 | 1,132k to 1,135k |
| arm, both ends asking (ACK_FREQUENCY) | 112.0, 112.0, 112.2, 112.2 | 1,114k |
| msquic | 111.8, 112.5, 112.5, 113.3 | 1,111k to 1,113k |

The lossless gap (103 against 112) is explained: the arm plus asking is level with msquic. It closes when the arm lands
and the asking default (the ACK_FREQUENCY item) follows.

**The arm, held** (`~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v2.diff`, merged onto HEAD's fuzz model,
which keeps `eliciting` for its PTO check). Release `~[.]`: 1,300 pass, 4 fail; the multipath ACK-path case passes now.

1. Executor, window that fits: HEAD exact 105,327,433 B/s, jittered 100,563,007; arm 111,261,953 and 98,979,425
   (jittered must reach 90% of exact).
2. ACK frequency, 10 Mbit/s and 100 ms: HEAD off 1,059,564, asking 1,064,462; arm 1,073,031 and 1,048,988 (98%), and
   one run that lowered its threshold where two are required.
3. A send-buffer-held writer's repair row: HEAD overflows 2 times with 3 IMMEDIATE_ACKs; the arm overflows 0 times (a
   threshold of 31, 1,208,329 B/s). A 120 KiB queue overflows 10 times with 4 asks but lowers nothing: not the cause.
4. SCReAM over the handover, seeds 0 and 1: aware 2,236,359 and 2,236,101 bytes after the spike against blind
   2,224,922 and 2,224,640 (31,250 more required). The arm lifts the blind runs (HEAD 2,173,923 to 2,204,795, least
   window 33.6 to 38.7 KB against 51.9 KB), and the aware runs lose 0.5%.

## Next

1. CI: 47526852816's last jobs and 47544681305 (1f488206 through 35ce072c: MSVC, ARM64, ASan, TSan, tidy, SCReAM/GCC).
2. Rotation (startup chain), carried whole from the system-time note. Then, in bulk-gap batches: the arm's four reds,
   each traced to a cause (exact rose 5.6% while jittered fell 1.6%; the 100 ms asking run fell 1.5%; the repair row's
   lowering; the blind SCReAM gain); a lost-report case with teeth; the flag deleted. The split link's 0 to 2
   reductions; the carried items: 64 KiB server sleeps, the 622-cycle send, the discriminator, the step, drain-excuse
   Next 4, the 4-turn ramp, single-datagram loss, the served 60 Hz RTT, the asking row.
3. ACK_FREQUENCY default (its carried items) with the split link's 262 against 19 ACK datagrams a MiB; then share
   remedies, BBR (one in three), Windows and macOS waits.
