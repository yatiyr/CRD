# 2026-12-05: NET-PATH, an ACK asked for no more packets than the window queues

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY on by default). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and win-debug tidy; no
cloud machine. **CI:** nothing to fix: 47436293543's only failure is win-tidy, which passes in 47460233964 (523cb3f6
through 57cac316; 13 jobs still running, none failed).

**Cause.** The 20 Mbit/s 50 ms early-loss pair asked for groups of 8 while CUBIC's window sat below the path's 125 KB
and queued nothing: 1.347 against 1.459 MB/s. Held to groups of 2 it moved 1.462. The oracle (98% of its pair, was
90%) failed on HEAD.

**Landed.** `quic_queued_packets` (the window's share of the smoothed RTT above min_rtt, `multiply_divide`);
`quic_ack_request` asks for no more packets an ACK than that, at the least across sending paths. Option still off.
Asking against not (MB/s, server ACKs): 50 ms 2.303/486 against 2.293/2,998, early loss 1.463/2,438 against
1.459/2,967; 4 ms 11.97/544 against 11.91/2,987, early loss 10.95/923 against 10.89/2,981; 200 ms 1.064/721 against
1.060/3,013, early loss 0.580/1,488 against 0.580/3,008. The case holds each geometry's threshold (31, 15, 31), its
delay (under 25 ms, 25 at 200 ms) and 98% of its pair. linux-gcc-debug: all 1,298 crd-net-tests cases, 19 guard
CTests (the full track tree); LLVM 22 tidy clean on the four sources; libFuzzer quic-connection corpus replay clean,
11,497 runs in 300 s (seed 43).

**Both ends asking** (the harness default flipped for one run each, not committed), `test_quic_congestion.cpp`:
bounded 52 of 57, HEAD's unbounded ask 50 of 57. The bound clears the BBR bottleneck case (6,350 overflows against
4,554 allowed) and Prague's L4S goodput (86.9% where 93% is held); Prague then queues 4,168 bytes against 4,000. Either
way the executor case's Prague 60 Hz row moves 87.1 MB/s where 112.5 is held and the LEO handover cases' blind arms
lose 49 to 78 handovers where 80 are asserted; bounded, the SCReAM and GCC handover case moves 2.19 MB after the
handover where 2.25 is held (the unbounded arm's report was cut before it). The grid acknowledges every packet at
once: its arm is `set_return_link`'s `ack_every`.

**Interop** (public-checks, the peers at the new receive-buffer default, the last batch's item): ngtcp2, picoquic and
msquic CTests pass. `picoquic_interop.py --ack-frequency`: the 4 MiB Prague relay rows three times, Cerid's client 9 of
9 with classic 0 (unasked, 3 of 9 failed on 2026-12-03), picoquic's 9 of 9; all 50 cases.

## Next

1. CI: 47460233964's 13 running jobs (MSVC, ARM64, clang-cl, win-asan, the `WSASendMsg` gather, the ring on TSan);
   the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches): the 64 KiB gap (785 against 804 best); the client's 33 to 48 ms outside its calls; the
   startup-loss and simulator rows that open real sockets re-read with the larger buffer.
3. ACK_FREQUENCY default: the five asking failures read to a cause, the grid's `ack_every` arm, a release board round
   with `--ack-frequency` (the queued share on the loopback), and the CPU clause against msquic's ACK rate.
4. Rotation (startup-loss chain), carried whole as in the receive-buffer note's item 3.
