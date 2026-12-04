# 2026-12-05: NET-PATH, a train's end-to-end datagrams as one gather vector, and where the system time is not

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the bulk gap's structural lever (the client's system time). User
decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
(linux-gcc-release, -debug) and win-debug here; no cloud machine. **CI:** nothing to fix: 47398217053 (96bac4c6)
has no failed job (16 passed, 6 running); 47426904236 (122a4043) is pending.

## Measured (scratch tools, not committed)

- Per GiB at 64 KiB windows (os.wait4 slopes, 5 to 12 interleaved rounds): user time is at or under msquic's at
  both ends (client 0.56 to 0.60 against 0.56 to 0.61 s, server 0.42 to 0.48 against 0.47 to 0.51); the gap is
  system time, client 0.15 to 0.22 against 0.11 to 0.14 and server 0.13 to 0.20 against 0.09 to 0.11.
- An LD_PRELOAD call counter, 1 GiB: the client made 9,462 `sendmmsg` (21,097 messages) and 1,750 `ppoll`; msquic's
  18,509 `sendmsg`, 12,721 `recvmmsg` and 3,185 `epoll_wait`. The server 8,688 `sendmmsg` and 8,713 `ppoll` against
  32,878 `recvmmsg`, 18,271 `epoll_wait` (14,398 polling) and 9,775 `sendmsg`. crd-net makes fewer calls; the io_uring
  receive reads every completion without one. Receive-buffer drops (`/proc/net/snmp`) are equal: 65 against 66.
- Not the cause: the io_uring receive (`CRD_NET_UDP_RING=0`, 16 and 8 buffers: totals 1.37 to 1.40 s a GiB for
  each), its task work deferred to the next kernel entry (`COOP_TASKRUN` with `TASKRUN_FLAG`: 1.40 against 1.31, more
  server sleeps, not kept), and the socket's ECN control message, `IP_RECVERR`, `IP_PMTUDISC_PROBE` and `IP_RECVTOS`
  (a bare GSO sender, 4 GiB, three rounds: 0.087 to 0.099 s a GiB with or without each).
- The one cost found: the client handed the host 756,085 iovecs a GiB, one a datagram. A bare GSO sender of 37 by
  1,472 bytes takes 0.104 s a GiB with 37 iovecs against 0.090 with one (five interleaved pairs, every pair).

## Change

`next_run` (udp.cpp) gathers each run of a train's datagrams that lie end to end as one vector, on Linux's
`sendmmsg` and Windows' `WSASendMsg`. `SendQueue`'s slots lie end to end, so a train of full datagrams is one:
20,652 vectors for 20,635 messages a GiB. The train-shape case now sends every shape laid out end to end, a byte
apart and a byte after every third datagram; merging across a gap (teeth) fails 10 shapes of both apart layouts.

## Board (`quic_board.py --workload bytes`, 5 rounds, both ends MiB per CPU-second, best and median)

- 64 KiB: 760 and 746 against HEAD's 728 and 722; the reverse order 763 and 747 against 743 and 713.
- 1 MiB: 787 and 754 against 758 and 724, the reverse 808 and 752 against 776 and 747, a third run 747 and 733
  against 783 and 748 (the server's column, which the change does not touch, moved most).

## Proof

Debug `[udp]` 35 cases (27 pass, 8 ring-only skip) and again with `CRD_NET_UDP_RING=0`, `[io-loop],[quic-client],
[quic-server],[send-queue]` 61 cases; win-debug `[udp],[io-loop],[quic-client],[quic-server]` 95 cases (7 skip);
the 19 CTest guards; LLVM 22 tidy clean on udp.cpp (win-debug and linux-gcc-debug) and test_udp.cpp.

## Next

1. The rest of the system-time gap needs kernel samples (`perf_event_paranoid` 2, no root here): one cloud run.
2. Carried: the server's 8 waits a MiB against 3.4; the jittered 60 Hz long-run collapse and version 12; the hold's
   two preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows.
