# 2026-12-05: NET-PATH, the client's system time is level with msquic's, and a canary PING keeps to the window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the structural levers first). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release,
-debug and linux-clang-fuzz; no cloud machine. **CI:** nothing to fix: 47514834890 and 47526852816 have no failed job.

**Client system time: level.** The 2026-12-04 reading (0.25 against 0.14 s a GiB) was each whole client under perf at
4 GiB. Measured now as the board does, the slope of os.wait4's ru_stime between 64 MiB and 1 GiB, interleaved rounds:
nine at 1 MiB windows read medians of 0.138 against msquic's 0.152 s a GiB, crd-net lower in six of nine; three earlier
three-round sets read 0.146, 0.160 and 0.148 (64 KiB) against 0.160, 0.143 and 0.143. Both ends together lead or match
msquic in every set (823 / 742, 811 / 769, 760 / 746, 696 / 692 MiB per CPU-second). A call-counting `LD_PRELOAD` shim
(scratch, TSC cycles) read the client's `sendmmsg` at 10.3 calls a MiB, 44.3 thousand cycles, 2.04 messages a call,
against msquic's `sendmsg` at 18.1 and 21.7 thousand: 622 against 537 cycles a datagram in one run, the loopback
receiver's kernel work among it.

**Board (`quic_board.py --workload bytes`, five rounds).** The bulk table now gives each end's system time per MiB;
`test_quic_board.py` holds the columns (22 pass), `--check --cross` passes. 1 MiB: 856 (median 847) against 799 (742),
then 833 (785) against 796 (757), system 106 and 121 us a MiB (server, client) against 87 and 106 in that best round.
64 KiB: 800 (788) against 802 (786). Server sleeps a MiB: 4.0 and 4.2 against 4.0 and 4.6 at 1 MiB; 3.5 against 2.7 at
64 KiB, where the server runs 1,782 against 1,746 and the client, which pays its wakes, 1,452 against 1,483: open.

**Canary PING (fixed).** `put_owed_ping` gave a due canary's PING to ACK-only packets with no room check. Instrumented
release `[net]`: 27 such PINGs without a datagram's room, 10 with the flight already over the window (up to 18.5 KB,
after reductions), against RFC 9002 section 7 (verified: only a PTO's probe or the packet entering recovery may pass).
It now waits for the floor's room, as a canary carrying data does. The fixture's `Filter` gains `took()` after each
receive and timer; `OverWindow` counts a send that raised its end's flight past the window by its own size. The hostile
datagram case checks both ends: 8 failures under the old rule, none now; the two PMTU fall cases check it too.

**Dry cut, on paper.** A floor-size eliciting packet after the 1439.045 ms grant would find the fall at 1484.045 ms
(span 44.7 ms, as CUBIC's trace shows), but it is a second send past the window. The dry cut stays held.

## Next

1. CI: 47514834890, 47526852816, then the first run holding 1acc2e99 through this batch (MSVC, ARM64, ASan, TSan, tidy;
   the SCReAM/GCC handover time). This push supersedes pending 47540686929: 1f488206 and 2b4d0242 have no hosted run.
2. Bulk gap batch two: the 64 KiB server sleeps (3.5 against 2.7); the client's send at 622 against 537 cycles a
   datagram (more runs); the netem boards (split link 103 against 112 MiB/s at 1 Gbit/s and 20 ms, its window cuts);
   then the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the drain-excuse note's
   Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the asking row; held writer.
3. Rotation (startup chain): the in-phase pair under P; the estimator on the jittered 1 ms host; the send-gap turn;
   P with a guarded return; the unit draft through version 13; RFC 9002 7.8 with the 2196 `Flow` row; the 500 us
   jittered row, the short cap at 60 Hz, rounding down's 750 us 119.33.
4. ACK_FREQUENCY default: CUBIC's LEO data taken, Prague's trajectory 0 cut, the explicit off, `ack_every`, a board
   round with `--ack-frequency`, the CPU clause. Other items: the share's remedies, BBR (one in three, a new oracle),
   the Windows poll set's short waits, the macOS waits.
