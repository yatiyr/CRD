# 2026-12-05: NET-PATH, the GRO blast loss closed, and why the dry-window cut finds a black hole late

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release only; no cloud machine. **CI:**
nothing to fix: 47514834890 and 47526852816 have no failed job and are still running.

**GRO blast loss: closed.** The operator's clause ("trace it and fix it, or choose the default from measurements on both
the blast and QUIC boards") was met by [trains through recvmmsg](2026-12-05-net-path-trains-through-recvmmsg.md) and
the [host's receive buffer](2026-12-05-net-path-host-receive-buffer.md). The blast board now asks the default (the
host's most) and prints the grant: 425,984 bytes on every row. Three rounds: coalescing through `recvmmsg` (the
default) received 374,816, 370,240 and 389,408 of 400,000 at 103 to 108 ns a datagram; the 64-buffer ring 364,384 to
392,096 at 114 to 118 ns; 256 buffers 343,648 to 365,888 at 126 to 134 ns; single datagrams 287,791 to 380,504 at 366 to
420 ns. Every loss is a full receive buffer (drops times 32 equals it), the host's `rmem_max` cap, as msquic's sockets
see. Close to the 2026-12-05 sweep (376,768 and 370,304).

**Dry-window cut against the PMTU fall case.** The arm (version 12's cut from the flight in use, applied to dry windows
too) reproduces: 60 Hz rows drop 218 to 101, 213 to 103 and 172 to 97 (the served jittered row 11.97 to 11.80 MB/s),
Prague 60 Hz 169 to 96; `[net]` fails only `test_quic_pmtu.cpp:1055` and the version 12 unit case's dry assertions.
Traced: the first loss after the fall cuts at 1439.045 ms. HEAD's dry window is cut from 556,045 bytes (CUBIC 389,231,
NewReno 278,022), still over the 272,679-byte flight, so large packets keep leaving and are lost; their losses, 40 ms
later, span the round trip the black-hole rule needs (found at 1479.26 ms, 85 ms after the fall). The arm cuts from the
flight (190,875 and 136,339), under it: nothing leaves until losses drain the flight, so NewReno's spanning loss
arrives at 1507.77 ms (113.5 ms, over the 110 ms bound) and CUBIC's at 1484.05 (90 ms).
RFC 7661 section 4.4.1 sets cwnd = max(pipeACK, LossFlightSize)/2 when loss is detected in the non-validated phase,
so the arm is that rule; HEAD's exclusion of dry windows is the deviation. The detector needs large sends during
recovery while the window is under the flight. RFC 6937's proportional rate reduction sends in proportion to what is
delivered, and the engine has none. The arm stays held, and the bound does not move. It lands with a recovery that
sends under the flight: PRR, gated as a new interface version, then the dry cut. Trace, arm and row print:
`~/cerid-track-c-build/arms/2026-12-05-dry-cut-pmtu-trace-and-rows.diff`.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12) and 47526852816. Then the first
   run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434, 1f488206 and c817ec8d (MSVC, ARM64, ASan,
   TSan, tidy).
2. Bulk gap batch two: PRR (RFC 6937) as the recovery's send, measured on the grid and the PMTU cases, then the dry
   cut over it. Then the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the
   asking row and the held writer.
3. Rotation after: ACK_FREQUENCY on by default; then the share's remedies, BBR (one in three, with a new oracle), and
   the macOS waits.
4. The startup chain, carried whole from the [turn drain note](2026-12-05-net-path-standing-turn-drain.md)'s Next 4.
