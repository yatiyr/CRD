# 2026-12-05: NET-PATH, the GRO blast loss closed, and why the dry-window cut finds a black hole late

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release only; no cloud machine. **CI:**
nothing to fix: 47514834890 and 47526852816 have no failed job and are still running.

**GRO blast loss: closed.** The operator's clause ("trace it and fix it, or choose the default from measurements on both
the blast and QUIC boards") was met by [trains through recvmmsg](2026-12-05-net-path-trains-through-recvmmsg.md) and the
[host's receive buffer](2026-12-05-net-path-host-receive-buffer.md). The blast board now asks the default (the host's
most) and prints the grant: 425,984 bytes on every row. Three rounds: coalescing through `recvmmsg` (the default)
received 374,816, 370,240 and 389,408 of 400,000 at 103 to 108 ns a datagram; the 64-buffer ring 364,384 to 392,096 at
114 to 118 ns; 256 buffers 343,648 to 365,888 at 126 to 134 ns; single datagrams 287,791 to 380,504 at 366 to 420 ns;
the 8-buffer ring 378,880 to 397,984 at 109 to 115 ns (the QUIC board chose `recvmmsg`). Every loss is a full receive
buffer (drops times 32 equals it), the host's `rmem_max` cap, as msquic's sockets see. Close to the 2026-12-05 sweep
(376,768 and 370,304).

**Dry-window cut against the PMTU fall case.** The arm (version 12's cut from the flight in use, applied to dry windows
too) reproduces: 60 Hz rows drop 218 to 101, 213 to 103 and 172 to 97 (the served jittered row 11.97 to 11.80 MB/s),
Prague 60 Hz 169 to 96; `[net]` fails only `test_quic_pmtu.cpp:1055` and the version 12 unit case's three dry
assertions (`test_congestion.cpp:1210`, `Ending::Dry`). Traced: the first loss after the fall cuts at 1439.045 ms.
HEAD cuts the dry window from 556,045 bytes (CUBIC 389,231, NewReno 278,022), over the 272,679-byte flight, so large
packets leave at the cut; their loss 40 ms later spans the round trip the black-hole rule needs (85 ms after the fall).
The arm cuts from the flight (190,875 and 136,339). CUBIC's window passes the 177,117 bytes the first pass left and
still sends at the cut (90 ms). NewReno's does not: its spanning loss was sent at 1467.77 ms, when a 96-loss pass
drained the flight under the window, and found at 1507.77 ms (113.5 ms, over the 110 ms bound).
**One fix tried:** RFC 9002 section 7.3.2 allows a single packet before an immediate reduction (the engine had none).
As a grant the next in-flight packet takes, it changed nothing: a 1,200-byte packet (the floor, which the black hole
carries) took it at 1439.045 ms, and the case still reads 113.5 ms. The arm stays held and the bound does not move.
It needs a large send at the cut. Candidates, all unmeasured: the grant kept for a retransmission of lost data; a
recovery that sends under the flight (RFC 9937's proportional rate reduction, which obsoletes RFC 6937, is not in the
standards register, and sends in proportion to what is delivered, here only small packets). RFC 7661 section 4.4.1
(read through a summariser) appears to cut a non-validated window from max(pipeACK, LossFlightSize)/2 at loss, which
is the arm's rule. Arms: `~/cerid-track-c-build/arms/2026-12-05-dry-cut-pmtu-trace-rows-and-grant.diff`.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12) and 47526852816. Then the first
   run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434, 1f488206 and c817ec8d (MSVC, ARM64, ASan,
   TSan, tidy).
2. Bulk gap batch two: a large send at the dry cut (the 7.3.2 grant kept for lost data's retransmission, then a
   recovery that sends under the flight), measured on the PMTU cases, the executor rows and the grid, then the dry
   cut over it. Then the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the
   asking row and the held writer.
3. Rotation after: ACK_FREQUENCY on by default; then the share's remedies, BBR (one in three, with a new oracle), and
   the macOS waits.
4. The startup chain: trace the in-phase pair under P (which cap, at what drain, whether standing persists); the
   estimator on the jittered 1 ms host; the send-gap turn alone; P with a guarded return; the unit draft, debug,
   fuzz, interop, boards, version 13. Carried: RFC 9002 7.8's rule with the 2196 `Flow` row, b without it; untraced:
   the 500 us jittered row under the old gate, why a cap one datagram short halves 60 Hz, rounding down's 750 us
   119.33.
