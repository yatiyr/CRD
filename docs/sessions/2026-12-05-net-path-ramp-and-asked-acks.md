# 2026-12-05: NET-PATH, no 64 KiB ramp, and an asking crd-net server takes msquic's ACK rate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release at 728672a3, HEAD's engine);
no cloud machine. **CI:** nothing to fix: 47436293543's one failure is win-tidy, which 523cb3f6 fixed; clang-cl and
linux-gcc-asan passed since, 6 jobs still run; 47451436729 (728672a3) was cancelled before any job ran.

**The 64 KiB ramp is not there.** Twelve one-round boards (`--workload bytes`), 64 KiB and 1 MiB windows alternating
six times, both ends MiB per CPU-second: crd-net 64 KiB 749 to 784 (median 758), 1 MiB 721 to 761 (746); msquic 778
to 819 (802) and 759 to 827 (783). Sender reductions over the 1 GiB run 21 to 35 (median 29.5) against 27 to 35 (31);
ACK datagrams 9 to 10 a MiB at both windows (msquic 8 to 10). The last note's 740 against 806 came from separate
invocations; crd-net stands at 0.92 to 0.98 of msquic at both windows.

**The server's ACKs to msquic's client were the missing min_ack_delay.** The board's crd-net server runs with
`ack_frequency` off, so msquic's client could not ask it. New arm (`--cross --ack-frequency`): the crossed pair with
the asking server. Four three-round runs (64 KiB and 1 MiB, twice): ACKs 15 to 17 a MiB fall to 9 (msquic's own pair 8
to 10, 81 to 85 data datagrams an ACK); both ends 771 to 783 against 760 to 794 MiB per CPU-second, msquic's client
1,367 to 1,403 against 1,352 to 1,422: no CPU moves, as with crd-net's own pairs on 2026-12-04. The server's sleeps
rise from 5.5 to 6.4 to 7.1 to 7.6 a MiB (fewer ACKs to send, a shorter turn). The count is closed; it is evidence for
the option's default (the row's item, whose window-limited cost and four connection tests still stand).

**The wake cost again, from the crossed pairs:** crd-net's client runs at 1,474 to 1,523 MiB per CPU-second against
msquic's server (3.1 to 3.6 sleeps a MiB) and 1,382 to 1,410 against its own (4.8 to 7.7): the sender pays the
receiver's wakes. msquic's own server sleeps 2.8 to 5.5.

**Landed:** `quic_board.py --cross --ack-frequency` adds "crd-net server asking, msquic client"; a unit test proves
its server is the asking program and its client msquic's (21 cases pass; teeth: pairing the plain server fails it).

## Next

1. CI: 47436293543's six running jobs (MSVC, ARM64, win-debug, win-asan, the stream fuzzer's MSVC build, the
   `WSASendMsg` gather, the ring case on TSan, the turn case's time on win-public-checks); win-tidy on the first
   finished run holding 523cb3f6; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap, batch two: the server's wakes (4.8 to 7.7 a MiB against msquic's 2.8 to 5.5), each costing the sender;
   the blast board with trains (GRO printed) and the ring's blast loss; the client's 33 to 48 ms outside its calls.
3. Rotation after it (carried whole from the last Next): a ceiling return that keeps the tail drop's lesson without
   returning into a fuller queue, the drain rule re-measured (version 12/13 arms) with its owed tests; a spurious tail
   drop's undo; NewReno's window under a frame at 60 Hz and 100 us after a halving; the window unvalidated under the
   cap (RFC 9002 7.8); the hold's preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows,
   BBR at most one batch in three, line cuts only on a body above 3% of the client's samples.
