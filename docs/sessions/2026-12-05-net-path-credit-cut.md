# 2026-12-05: NET-PATH, version 12 cuts a window the data left unused from the flight in use

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two (item 2 of the
[discriminator note](2026-12-05-net-path-standing-queue-discriminator.md)). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 only; no cloud machine. **CI:** nothing to fix
(47510340585 and 47514834890: no failed job, still running).

**Landed (interface version 12).** A window controller's reduction starts from the flight in use (the largest of this
round's and the last's, never under the initial window) when the window held no send in those rounds, the data (the
application's or the peer's credit) ran out in one of them, and the window is not dry (RFC 7661's non-validated phase).
A live swap counts its predecessor's hold as the window's, so its first round keeps the cut from the window.

**Narrowing, `[net]` failed assertions:** the earlier arm (any window above the flight) 28; excluding rounds the window
held 6 (the 16 pins, 799, SCReAM, Prague and `lowered` pass); requiring that the data ran out 3 (PMTU only), and the 36
`Flow` rows of the 20 ms note equal version 11's (a pacer-only window would have been filled unpaced: the 250 us, 32
KiB, 2 ms row had fallen from 99.6 to 75.0, a Reno sawtooth where the train cap paced it at the link); excluding dry
windows and flooring at the initial window 0 (the canary's 10,304-byte datagram window had been cut from a 7,502-byte
flight).

**Executor case, version 11 against 12** (MB/s second half, drops, reductions, whole transfer ms):

| host, 1 MiB credit | version 11 | version 12 |
| --- | --- | --- |
| 500 us | 123.1 / 309 / 3 / 434.5 | 120.1 / 164 / 2 / 434.5 |
| 500 us jittered | 119.8 / 239 / 3 / 434.8 | 120.2 / 165 / 2 / 434.3 |
| 750 us | 120.0 / 544 / 3 / 447.8 | 120.2 / 339 / 2 / 448.5 |
| 50 us, 10 Gbit/s | 1202.7 / 298 / 3 / 43.45 | 1203.0 / 151 / 2 / 43.45 |

Other rows keep rate and drops. Held: cutting dry windows too (60 Hz drops 218 to 101, 3.500 s for 3.517) finds PMTU
1055's black hole late; the discriminator over version 12 adds a 1 ms reduction and fails `mixed.first` (166 vs 170).

**Proof:** a unit case (NewReno, CUBIC, Prague; versions 11 and 12; ran out, paced, filled, dry, the initial floor, a CE
mark, an undo restoring the uncut window, a live swap, whose seed fails it when removed); release `[net]`, debug `~[.]`
(1,302 cases), `[.netns]`, the 19 `crd-check`/`crd-no-` guards, the ngtcp2, picoquic and msquic interop and board check;
`fuzz_congestion` replay and 240 s (392,170 runs); tidy clean. Boards against 8a4e2dc2 (MiB per CPU-second, both ends):
loopback 64 KiB 513 and 487 against 525 and 492 (no reduction in either arm: the cut cannot run), 1 MiB 824 against
822, netem 1 Gbit/s 10 ms 4 MiB 114 against 117 (median 114 against 113). The board refuses a 100-packet netem queue
(its drops), so that row stays with `quic_interop.py`.

## Next

1. CI: 47510340585, 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12); the first run holding
   1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434 and this note's commits (MSVC, ARM64, ASan, TSan, tidy).
2. Rotation (next batch): the startup chain (flight-in-use note's Next 3); then the share's remedies, BBR (one in
   three, a new oracle), ACK_FREQUENCY on by default, macOS waits.
3. Bulk gap: the dry-window cut against PMTU 1055; the discriminator (the one-turn leader's zero reductions as its
   oracle); the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the GRO blast loss; carried: the
   drain-excuse note's Next 4, the 4-turn ramp after a stall, single-datagram loss, the served 60 Hz rows' RTT, the
   asking row and the held writer.
