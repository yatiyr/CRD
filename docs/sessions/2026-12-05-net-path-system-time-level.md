# 2026-12-05: NET-PATH, the client's system time is level with msquic's, and the dry cut's last candidate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the structural levers first). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release at
2b4d0242 only; no cloud machine. **CI:** nothing to fix: 47514834890 and 47526852816 have no failed job (still running).

**Client system time (carried since 2026-12-04 at 0.25 against 0.14 s a GiB): level.** User and system seconds per GiB
per end, the slope between 64 MiB and 1 GiB, three interleaved rounds a set, medians (client sys crd-net / msquic):
1 MiB windows 0.146 / 0.160 and 0.160 / 0.143; 64 KiB 0.148 / 0.143. Both ends together lead or match msquic in every
set (811 / 769, 760 / 746 and 696 / 692 MiB per CPU-second). A call-counting `LD_PRELOAD` shim (scratch, TSC cycles per
call) at 1 GiB and 1 MiB windows: the client's `sendmmsg` 10.3 calls a MiB at 44.3 thousand cycles, 2.04 messages a
call, against msquic's `sendmsg` 18.1 at 21.7 thousand: 622 against 537 cycles a datagram, the loopback receiver's
kernel work among it; that one-run 16% is within the sets' spread.

**Board (`quic_board.py --workload bytes`, five interleaved rounds).** The bulk table now gives each end's system time
per MiB (ru_stime); `test_quic_board.py` holds the columns (22 tests pass) and `--check --cross` passes.
- 1 MiB: crd-net 856 (median 847) against msquic 799 (742) MiB per CPU-second, wall 1,395 against 1,438; again 833 (785)
  against 796 (757), wall 1,439 against 1,387, system 106 and 121 us a MiB (server, client) against 87 and 106.
- 64 KiB: 800 (788) against 802 (786), wall 1,407 against 1,410.
- Server sleeps a MiB: 4.0 and 4.2 against 4.0 and 4.6 at 1 MiB; 3.5 against 2.7 at 64 KiB, where crd-net's server
  costs less (1,782 against 1,746 MiB per CPU-second) and the client 1,452 against 1,483.

**Dry cut, checked on paper from the large-grant trace.** A floor-size eliciting packet right after the 1439.045 ms
grant: its acknowledgement near 1479 ms declares the older large ones lost (span 34.4 ms) and the time threshold the
granted one at 1484.045 ms, span 44.7 ms against the 40 needed, as CUBIC's trace shows at that instant (count 3),
about 90 ms after the fall against the 110 ms bound. But it is a second send past the window at a reduction, and RFC
9002 section 7 lets only a probe timeout's probe or the one packet entering recovery pass it. The dry cut stays held.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12), 47526852816, then the first
   finished run holding 1acc2e99 through 2b4d0242 (MSVC, ARM64, ASan, TSan, tidy; the SCReAM/GCC handover time).
2. Bulk gap batch two: the netem boards (the lossless split link's 103 against msquic's 112 MiB/s wall at 1 Gbit/s
   and 20 ms, the receiver's window cut there), then the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU
   one-end 1114); the drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz
   rows' RTT; the asking row and the held writer.
3. Rotation (startup chain): the in-phase pair under P; the estimator on the jittered 1 ms host; the send-gap turn;
   P with a guarded return; the unit draft through version 13; RFC 9002 7.8 with the 2196 `Flow` row; the 500 us
   jittered row, the short cap at 60 Hz, rounding down's 750 us 119.33.
4. ACK_FREQUENCY default: CUBIC's LEO data taken, Prague's trajectory 0 cut, the explicit off, `ack_every`, a board
   round with `--ack-frequency`, the CPU clause. Other items: the share's remedies, BBR (one in three, a new oracle),
   the Windows poll set's short waits, the macOS waits.
