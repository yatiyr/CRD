# 2026-12-05: NET-PATH, the receive ring's task work without interrupts, and the bulk gap timed per call

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here; no cloud machine. **CI:** nothing to fix:
47398217053 (96bac4c6) has no failed job (2 running); 47432530584 (873d92bf) pending.

## The user and system split was the instrument's

WSL2's kernel samples user and system time at its 250 Hz tick (`CONFIG_TICK_CPU_ACCOUNTING`), so the earlier batch's
"user at or under msquic's, the gap is system time" does not hold. Timed per call instead (an `LD_PRELOAD` shim reading
each call's thread CPU, 64 MiB against 1 GiB, 64 KiB windows, medians of five interleaved rounds, twice), per GiB:

| end | crd-net total | in calls | outside | msquic total | in calls | outside |
|---|---|---|---|---|---|---|
| client | 731 to 761 ms | 139 to 156 | 586 to 601 | 686 to 693 | 126 to 130 | 549 to 553 |
| server | 634 to 642 | 103 to 132 | 483 to 527 | 592 to 607 | 120 to 125 | 455 to 464 |

The send itself costs crd-net 132 to 152 ms against msquic's 115 to 117 (a loopback sender pays the delivery too); the
rest of each end's gap lies outside the calls. With `CRD_NET_UDP_RING=0` the server reads 579 to 590 ms, under msquic.

## Change and proof

The receive ring posted each train's completion by interrupting the reading thread (task work signalled by IPI). It now
sets `COOP_TASKRUN` with `TASKRUN_FLAG`, as the zero-copy send does, and `ring_next` enters the host once when the
completion queue is empty but the flag is set (`run_task_work`, which the send's `collect` now shares). A wait runs it
as it enters (`ppoll` restarts past the flagged work). New case: a thread that made no call while 32 datagrams arrived
reads them all, in order and exact, by one receive and by `wait_readable(0)` then a receive. Teeth: without the
receive's flush 130 of its 140 assertions fail. Debug: all 1294 crd-net-tests cases (8 skipped), `[udp]` again with
`CRD_NET_UDP_RING=0`; LLVM 22 tidy clean on both files.

Measured: the server passes the two-run 2% rule; both ends do not clearly. Shim (precise totals): server 615 and
617 ms a GiB against 634 and 635 (-3%), client 757 and 741 against 761 and 731, both ends 1,372 and 1,358 against
1,395 and 1,366 (-1.6%, -0.6%); unshimmed (`ru.py`, five rounds) both ends 1.325 against 1.333 s. Board
(`quic_board.py --workload bytes --window 65536`, one run each way, five and seven rounds): server 1,808 and 1,777 MiB
per CPU-second against 1,711 and 1,709 (+5.7%, +4.0%); both ends best 800 and 795 against 770 and 773, median 746 and
761 against 757 and 736 (one median fell); wall 1,516 and 1,531 against 1,398 and 1,450 MiB/s; msquic in the first run
832 best and 829 median, so crd-net stays 4 to 11% under it at 64 KiB. Server sleeps rose to 5,582 a GiB from 3,517
(`ru.py`), its cause not yet read. A kernel before 5.19 now refuses the ring at its setup (EINVAL), not its first
receive. No crd-net waiter waits on a ring it does not hold: `IoLoop::run` polls (and so takes every receive over)
before its first wait, and the hosts and the board wait on the thread that receives. Also: `crd-check`/`crd-no-` and
`crd-net-udp*` CTests on linux-gcc-debug (20 of 20), win-debug builds crd-net-tests (the case skips: no ring there),
clang-format clean on the added lines.

## Next

1. CI: 47398217053's two running jobs; the first finished run holding 6706bc9c through this batch (MSVC, ARM64,
   clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather), its Linux and TSan lanes' new ring case first;
   win-debug-scalar's DX12 curve case in the next run whose tier holds it (47342913403 ended cancelled, no rerun).
2. Rotation (one batch): the startup-loss trade-off (750 and 500 us polled hosts' first slow start at or under the
   50 us host's drops), with the jittered 60 Hz collapse and version 12, the hold's two preconditions, the Prague
   sub-millisecond arm and the bottleneck fixture's 1 ms rows carried (the row's dated Remaining).
3. Bulk gap after it: the server's sleeps (5,582 a GiB with this change, msquic's waits 3.4 a MiB); the msquic ratio
   in five rounds both orders at 64 KiB and 1 MiB; the ring's place by default with GRO (24 ms a GiB over `recvmmsg`;
   its blast loss, 2 to 10% against 18 to 20% without GRO in 2026-11-21, measured again with trains); the client's
   33 to 48 ms outside its calls (a user-code profile; line cuts only on a body above 3%).
