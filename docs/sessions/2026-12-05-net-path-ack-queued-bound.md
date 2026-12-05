# 2026-12-05: NET-PATH, an ACK asked for no more packets than the window queues

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY on by default). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 (linux-gcc-debug,
linux-gcc-public-checks); no cloud machine. **CI:** nothing to fix: 47436293543's only failure is win-tidy (fixed by
523cb3f6); 47460233964 (523cb3f6 through 57cac316) was still running at my read.

**Cause, swept.** The 20 Mbit/s 50 ms early-loss pair asked for a quarter window (groups of 8) while CUBIC's window sat
below the path's 125 KB and queued nothing: 1.347 against 1.459 MB/s (92.4%). The same run held to groups of 2 moved
1.462: the group's hold is the whole cost. The oracle (`lost` at 98% of its pair, was 90%) failed on HEAD.

**Landed.** `quic_queued_packets`: the window's share of the smoothed RTT above min_rtt (`multiply_divide`, exact at
any size); `quic_ack_request` asks for no more packets than that, as well as a quarter window, at the least across
sending paths. A packet an ACK holds back is one the path does not get unless the queue covers it, so a window the
path drains at once keeps RFC 9000's ACK every second packet. Option still off by default.

| geometry (rate, round trip) | off | on | off, early loss | asking, early loss |
|---|---|---|---|---|
| 20 Mbit/s, 50 ms | 2.293 MB/s, 2,998 ACKs | 2.303, 486 | 1.459, 2,967 | 1.463, 2,438 (HEAD 1.347, 666) |
| 100 Mbit/s, 4 ms | 11.91, 2,987 | 11.97, 544 | 10.89, 2,981 | 10.95, 923 |
| 10 Mbit/s, 200 ms | 1.060, 3,013 | 1.064, 721 | 0.580, 3,008 | 0.580, 1,488 |

Tests: `quic_queued_packets` and the bound at every power of two (unit), the connection case over the three
geometries (each asking run at 98% of its pair or better, never more ACKs, a full buffer a fourth of the ACKs or
fewer). linux-gcc-debug: all 1,298 crd-net-tests cases (8 skipped).

**With both ends asking** (the harness default flipped for one run, not committed): 52 of 57 of
`test_quic_congestion.cpp`'s cases pass, the never-blocked peer, stream windows and sent storage among them. Failing:
the executor case's Prague 60 Hz frame row (87.1 MB/s where 112.5 is held), Prague's L4S step (4,168 bytes queued
against 4,000), and three LEO handover cases (blind arms lose 52 to 78 handovers where 80 are asserted; the SCReAM
and GCC case's aware arm moves 2.19 MB after the handover where 2.25 is held). Those hold the default. The window
controllers' grid acknowledges every packet at once, so the option cannot reach it.

**Interop** (linux-gcc-public-checks, the peers at the new receive-buffer default, closing the last batch's item):
ngtcp2, picoquic and msquic CTests pass (304, 153 and 3 s). Asking (`picoquic_interop.py --ack-frequency`): the
4 MiB Prague relay rows three times, Cerid's client 9 of 9 with classic 0 (the cadence unasked failed 3 of 9 on
2026-12-03), picoquic's 9 of 9; all 50 cases pass. libFuzzer quic-connection: corpus replay clean, 11,497 runs in
300 s (seed 43), no artifact.

## Next

1. CI: the first finished run holding 523cb3f6 through this batch (win-tidy, MSVC, ARM64, clang-cl, the stream
   fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on TSan, the turn case's time on win-public-checks);
   the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches): the 64 KiB gap left (785 against 804 best); the client's 33 to 48 ms outside its calls;
   the startup-loss and simulator rows that open real sockets re-read with the larger buffer.
3. ACK_FREQUENCY default: the five cases failing with both ends asking, each read to a cause; the board's asking
   arm's CPU clause read against the 2026-12-04/05 counts (msquic's ACK rate moved no CPU).
4. Rotation, the startup-loss chain's turn, carried whole: the 60 Hz collapse's spurious loss and a spurious tail
   drop's undo; the cap held to a turn's drain, the drain rule (v13) as one composite with its owed tests; a ceiling
   return that keeps the tail drop's lesson; NewReno's window under a frame at 60 Hz and 100 us after a halving;
   RFC 9002 7.8's unvalidated window; the hold's preconditions, the Prague sub-millisecond arm, the bottleneck
   fixture's 1 ms rows; BBR at most one batch in three; line cuts only on a body above 3% of the samples.
