# 2026-12-05: NET-PATH, a train's end-to-end datagrams as one gather vector, and where the system time is not

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap (client system time). User decision on record (2026-11-01):
"I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2, win-debug and win-clang-cl here; no
cloud machine. **CI:** nothing to fix: 47398217053 (96bac4c6) has no failed job (6 running); 47426904236 pending.

## Measured (scratch tools, not committed; per GiB at 64 KiB windows, 5 to 12 interleaved rounds)

- User time is at or under msquic's (client 0.56 to 0.60 against 0.56 to 0.61 s, server 0.42 to 0.48 against 0.47
  to 0.51); system time is the gap (client 0.15 to 0.22 against 0.11 to 0.14, server 0.13 to 0.20 against 0.09 to 0.11).
- Calls (an LD_PRELOAD counter, 1 GiB): client 9,462 `sendmmsg` and 1,750 `ppoll` against msquic's 18,509 `sendmsg`,
  12,721 `recvmmsg` and 3,185 `epoll_wait`; server 8,688 `sendmmsg` and 8,713 `ppoll` against 32,878 `recvmmsg`,
  18,271 `epoll_wait` and 9,775 `sendmsg`. Receive-buffer drops equal (65 against 66, `/proc/net/snmp`).
- Not the cause: the io_uring receive (off, 16 or 8 buffers: 1.37 to 1.40 s both ends each), its task work deferred
  (`COOP_TASKRUN`: 1.40 against 1.31, more server sleeps; not kept), the ECN control message, `IP_RECVERR`,
  `IP_PMTUDISC_PROBE`, `IP_RECVTOS` (a bare GSO sender: 0.087 to 0.099 s with or without each).
- Found: 756,085 iovecs a GiB, one a datagram. A bare GSO sender of 37 by 1,472 bytes: 0.104 s a GiB with 37 iovecs
  against 0.090 with one, five interleaved pairs, every pair.

## Change and proof

`gather_run` (udp.hpp, beside `segment_train`) hands `sendmmsg` and `WSASendMsg` each end-to-end run of a train as one
vector; `SendQueue`'s slots lie end to end, so the board's 20,635 messages a GiB take 20,652 vectors. Tests:
`gather_run` from every start of three layouts (end to end, a byte apart, a byte after every third) and over
backwards or overlapping datagrams; a send queue's full train is one vector before and after a flush, a short one a
vector each; the real-socket train-shape case in the three layouts. Teeth: merging across a gap fails 10 shapes;
never merging fails 15 and 2 checks. Debug `[udp]` 36 cases (also with `CRD_NET_UDP_RING=0`), the loop, client,
server and host cases (62), win-debug 97 cases, win-clang-cl builds, the 19 guards, LLVM 22 tidy clean.

## Board (`quic_board.py --workload bytes`, 5 rounds, both ends MiB per CPU-second, best and median)

The mechanism bounds the gain near 1% of both ends' CPU (0.014 of 1.38 s): consistent at 64 KiB (760 and 746
against 728 and 722, reversed 763 and 747 against 743 and 713), within noise at 1 MiB (787/754 against 758/724,
808/752 against 776/747, 747/733 against 783/748). Against msquic at HEAD (one run, 3 rounds): 823/786 against
799/797 at 1 MiB, 738/724 against 820/804 at 64 KiB.

## Next

1. CI: 47398217053's six running jobs, then the first finished run holding 6706bc9c through this batch (MSVC,
   ARM64, clang-cl, the stream fuzzer's MSVC build); win-debug-scalar's DX12 curve case in the next run with it.
2. Bulk gap (batch two of two): the msquic ratio in five rounds both orders; the system time split locally (each
   call's CPU timed), kernel samples (a cloud run or the user's sudo) only if that cannot tell; server waits 8 vs 3.4.
3. Rotation, then carried: the jittered 60 Hz collapse and version 12; the hold's two preconditions, the Prague
   sub-millisecond arm, the bottleneck fixture's 1 ms rows; line cuts only on a profile body above 3%.
