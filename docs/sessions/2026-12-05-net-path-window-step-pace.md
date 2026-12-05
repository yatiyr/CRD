# 2026-12-05: NET-PATH, a fixed window's update step flips at turn granularity, measured and held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release here; no cloud machine. No engine
change landed. **CI:** nothing to fix: 47493660669 has no failed job (7 still running); cd3006d0 has no run yet.

**Board** (`quic_board.py --workload bytes`, five rounds, each order once): HEAD reads 787 and 799 MiB per CPU-second
against msquic's 816 and 825 at 64 KiB windows, and 834 and 838 against 810 and 812 at 1 MiB. Its server sleeps 4.3 to
4.8 times a MiB against msquic's 3.3 to 4.9, no longer twice msquic's. The stale "16 against 3.4" lever is gone.

**Written-ACK rule on HEAD.** v3 alone is red in four cases: the executor row, the 200 ms asking row (98% and
`lowered >= 2`), the held writer's 128 KiB run, and SCReAM's handover. In the held-writer run the arm moves 1,208,329
B/s against 1,199,035 and the queue never overflows, so the run's premise is gone. The executor row: exact 105.3 to
111.3 MB/s, jittered 100.6 to 99.0.

**Cause of the executor row (traced per turn).** The cause is the link's idle time over the second half, and which
limit held the sender at the turn before. With the 774,272-byte window that fits the path, HEAD's exact host idles 11.1
ms on credit and 9.9 ms otherwise in 159 ms. The jittered host idles 19.9 ms on credit in 166 ms. The stream window sits
at its maximum, yet it used eighth steps on only 85 of 159 turns. `take_update` judges the reader's pace by time alone,
on the assumption that one step's share was read. A turn that reads past a step without crossing the next one makes
the next interval two turns long. The step then falls to halves, and the sender waits for credit.

**Arm** (`arms/2026-12-05-window-byte-pace.diff`): judge the pace by what was actually read since the last update (at
least the share): `interval < 4 rtt * read / window`. It is unchanged when the update comes exactly at the step. Results:
- Every fits-row turn steps at eighths.
- Exact 105.3 to 120.3 MB/s, jittered 100.6 to 119.6, Prague 111.0 to 120.1; the 64 KiB row 32.8 to 39.8.
- With v3 on top, the executor and multipath cases pass. Still red: the asking row (104,898,800 against 105,157,038
  needed, unchanged), the held writer's premise and SCReAM.
- Board: no move (64 KiB 816/753 against 787/763, then 797/762 against 799/772).
- Full suite on the arm alone: 1 red, the multipath dark path (7 packets on the returned path where more than 16 are
  held).

**Held:** the 1 MiB executor rows fall: CUBIC exact 119.7 to 116.2, jittered 118.8 to 112.8 (drops 53 to 82, one
reduction), and the 60 Hz rows fall 1 to 3%. HEAD with a 4x stream window and its own rule reads exact 119.0 and
jittered 116.6, with 199 to 227 drops and 1 to 2 reductions. So HEAD's 1 MiB result rested on the flip-flop holding the
flight under the queue. The controller's own first slow start then drops 174 to 227 datagrams, and the train cap
settles at 125 to 131 KB.

## Next

1. CI: 47493660669's running jobs. In the first run holding 1acc2e99 and bbf7b95e: MSVC, ARM64, ASan, TSan on the new
   cases; the ring case on TSan, the board check's time on hosted public-checks, and win-debug-scalar's DX12 curve.
2. Land the byte-paced step once the 1 MiB and 60 Hz executor rows hold HEAD's rates. The cause: the coarse host's first
   slow start with credit unbound (the startup chain). Also land the multipath case's returned-path share (its
   transfer's length against the returned window, HEAD still green, and a mutation that keeps data off still red). Add
   unit cases for a read past the share, a blocked update under it, a window the step does not divide, and RTT 0. Then
   replay and fuzz `fuzz_quic_stream`.
3. Then the written rule with the pace rule: the asking row, SCReAM's handover, and the held writer's premise.
4. Rotation, the other item: BBR (one in three), macOS waits, a coarse host's fair share, single-datagram loss. The
   startup chain's item 4 follows.
5. Carried: SCReAM's seed 2 rows, the poll set's `WSAPoll` tail, timer cost and wake latency, a spurious tail drop's
   undo, ACK_FREQUENCY on by default, the repair-ask room arm, and the 64 KiB board gap (3% under msquic).
