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

Measured: the server 615 and 617 ms a GiB against 634 and 635 (two shim runs, -3%; the client level), and the board
(`quic_board.py --workload bytes --window 65536`) server 1,808 and 1,777 MiB per CPU-second against 1,711 and 1,709
(+5.7%, +4.0%), both ends best 800 and 795 against 770 and 773, median 746 and 761 against 757 and 736 (one run each
way, five and seven rounds). A kernel before 5.19 now refuses the ring at its setup (EINVAL), not its first receive.

## Next

1. CI: 47398217053's two running jobs; the first finished run holding 6706bc9c through this batch (MSVC, ARM64,
   clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather); win-debug-scalar's DX12 curve case in the next
   run whose tier holds it (47342913403 ended cancelled with no rerun).
2. Rotation (one batch): the startup-loss trade-off (750 and 500 us polled hosts' first slow start at or under the 50 us
   host's drops).
3. Bulk gap after it: the ring's place by default with GRO (its copy and task work cost 24 ms a GiB over `recvmmsg`;
   its blast loss, 2 to 10% against 18 to 20% in 2026-11-21's board without GRO, measured again with trains), the
   client's 33 to 48 ms outside its calls (a user-code profile, line cuts only on a body above 3%), server waits.
