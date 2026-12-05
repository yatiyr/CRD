# 2026-12-05: NET-PATH, a fixed window's update step flips at turn granularity, measured and held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change
landed. **CI:** nothing to fix: 47493660669 has no failed job (7 still running); cd3006d0 has no run yet.

**Board** (`quic_board.py --workload bytes`, five rounds, each order once). HEAD against msquic, in MiB per CPU-second:
787 and 799 against 816 and 825 at 64 KiB; 834 and 838 against 810 and 812 at 1 MiB. HEAD's server sleeps 4.4 times
a MiB at 64 KiB against msquic's 3.5 and 3.3, and 4.3 and 4.4 at 1 MiB against 4.9 and 3.8. It matches msquic at
1 MiB only.

**Written rule (v3) on HEAD**, four reds:
- the executor: exact 105.3 to 111.3 MB/s, jittered 100.6 to 99.0;
- the asking case: the 98% check, and `lowered >= 2` on the 2.5 MB/s row, not read yet;
- the held writer's 128 KiB run: 1,208,329 against 1,199,035 B/s with no overflow, so its premise is gone;
- SCReAM's handover.

With the window and repair arms (`arms/2026-12-05-zstack.diff`), v0 and v5 give the same reds: the 98% check goes
green, while the multipath case and the 1 MiB executor drops go red.

**Executor cause** (per-turn trace of the link's idle time). On the 774,272-byte row that fits the path, HEAD's exact
host idles 11.1 ms on credit and 9.9 ms otherwise, out of 159 ms; the jittered host idles 19.9 ms on credit, out of 166.
The stream window is at its maximum, yet it steps by eighths on only 85 of 159 turns: `take_update` judges pace by time
alone, as if exactly a share had been read. Inferred, not traced: a turn read past a step stretches the next interval to
two turns, and the step falls to halves.

**Arm** (`arms/2026-12-05-window-byte-pace.diff`; with v3 and the trace, `...-byte-pace-v3-and-trace.diff`): pace is
judged by the bytes read since the last update, at least the share. Every turn then steps by eighths:
- exact 105.3 to 120.3 MB/s, jittered 100.6 to 119.6, Prague 111.0 to 120.1;
- with v3, the executor and multipath cases pass;
- the board does not move: at 64 KiB, arm and HEAD read 816/753 and 787/763, then 797/762 and 799/772; at 1 MiB,
  811/795 and 834/812, then 844/812 and 838/817.

**Held.** The arm alone fails three things:
- the multipath dark path sends 7 packets on the returned path, where more than 16 are held;
- the 1 MiB executor rows fall: CUBIC exact 119.7 to 116.2, jittered 118.8 to 112.8 (53 to 82 drops);
- the 60 Hz rows fall 1 to 3%, and two of them reach 389 and 379 drops against 213 and 172.

With a 4x stream window, credit never binds and both rules read 119.0 and 116.6 at 199 to 227 drops. The arm's 1 MiB
loss therefore lies where its credit still binds (7 to 14 turns).

## Next

1. CI: 47493660669's running jobs. In the first run holding 1acc2e99 and bbf7b95e: MSVC, ARM64, ASan and TSan on the new
   cases; the ring case on TSan; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve.
2. Rotation, other item: BBR (one in three), macOS waits, a coarse host's fair share, single-datagram loss. Then the
   startup chain's item 4.
3. Bulk gap: land the byte-paced step once the 1 MiB rows, the 60 Hz rows and the multipath case hold. It needs unit
   cases (a read past the share, a blocked update under it, a window the step does not divide, RTT 0) and
   `fuzz_quic_stream`. Then the written rule's asking row, `lowered >= 2`, SCReAM and the held writer's premise.
4. Carried:
   - the client's system time, timed per call ([ring note](2026-12-05-net-path-ring-task-work.md));
   - the unbounded shape;
   - a second 1 MiB run;
   - the lossy netem and split rows;
   - the 200 ms row's 60 asks and the room arm;
   - the jittered-host gap, which closes with the arm;
   - SCReAM's seed 2;
   - the `WSAPoll` tail;
   - timer cost and wake latency;
   - the tail drop's undo;
   - ACK_FREQUENCY on by default.
