# 2026-12-05: NET-PATH, version 12 cuts a window the data left unused from the flight in use

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two, item 2 of the
[discriminator note](2026-12-05-net-path-standing-queue-discriminator.md). User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and linux-clang-fuzz; no cloud
machine. **CI:** nothing to fix: 47510340585 and 47514834890 have no failed job (both still running).

**Landed (interface version 12).** A window controller's reduction starts from the flight in use (the largest of this
round's and the last round's, never under the initial window) when the window held no send in those rounds, the data
(the application's or the peer's credit) ran out in one of them, and the flight was over half the window (not RFC 7661's
non-validated phase). `congestion.cpp` `reduce_window`; header and S66 of the design say so.

**How the arm was narrowed** (`[net]`, failed assertions): the previous note's arm, any window above the two-round
flight, failed 28. Excluding rounds the window held: 6 (the 20 ms `Flow` row's two algorithms, the coarse share's
`coarse.use` 956 against 970, PMTU 1055, 1277, 1278); the 16 pins, 799, SCReAM, Prague and `lowered` pass, as their
windows held sends. Requiring that the data ran out (a pacer-only window keeps its cut: unpaced it would have been
filled, RFC 9002 section 7.8): 3, the PMTU ones, and the 36 `Flow` rows of the 20 ms note (1 ms and 250 us hosts beside
exact ones, 9 paths, both algorithms) equal version 11's exactly. The 250 us, 32 KiB, 2 ms row had fallen to 75.0 and
85.4 (version 11: 99.6, exact host 82.7 and 92.9): a cut from its 283 KB flight left it a Reno sawtooth where the
train cap had paced it at the link. Excluding dry windows and flooring at the initial window: 0 of 41,117,733.
The canary case (1277) was a datagram-only window of 10,304 bytes cut from its 7,502-byte flight to 5,251; it then
held 4 datagrams.

**Executor case, version 11 against 12** (MB/s second half, drops, reductions, whole transfer ms):

| host, 1 MiB credit | version 11 | version 12 |
| --- | --- | --- |
| 500 us | 123.1 / 309 / 3 / 434.5 | 120.1 / 164 / 2 / 434.5 |
| 500 us jittered | 119.8 / 239 / 3 / 434.8 | 120.2 / 165 / 2 / 434.3 |
| 750 us | 120.0 / 544 / 3 / 447.8 | 120.2 / 339 / 2 / 448.5 |
| 50 us, 10 Gbit/s | 1202.7 / 298 / 3 / 43.45 | 1203.0 / 151 / 2 / 43.45 |

Every other row keeps its rate and drops (Prague 500 us: 432.0 ms against 431.5). Also measured, held: cutting dry
windows too takes the 60 Hz rows from 218, 213, 172 drops to 101, 103, 97 (3.500 s against 3.517) but finds PMTU
1055's black hole late; the standing-queue discriminator over version 12 adds a reduction to the 1 ms rows and fails
the coarse share's `mixed.first` (166 against 170).

**Proof:** a unit case (NewReno and CUBIC, versions 11 and 12: the data ran out, the pacer alone, the window's hold, a
dry window, the initial-window floor); all `[net]` cases on linux-gcc-release; `fuzz_congestion` replay and 240 s.

## Next

1. CI: 47510340585, 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12), then the first run
   holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434 and this commit (MSVC, ARM64, ASan, TSan, tidy).
2. Rotation (next batch): the startup chain (flight-in-use note's Next 3); then the share's remedies, BBR (one in
   three, a new oracle), ACK_FREQUENCY on by default, macOS waits.
3. Bulk gap: the dry-window cut against PMTU 1055 (trace the late black hole); the discriminator with the one-turn
   leader's zero reductions as its oracle; the step (its five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   default receive path's GRO blast loss.
4. Carried: the drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz
   rows' turn-quantised RTT; the asking row and the held writer.
