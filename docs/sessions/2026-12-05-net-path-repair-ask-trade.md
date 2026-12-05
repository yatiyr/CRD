# 2026-12-05: NET-PATH, a held writer's repair asks: what separates the 200 ms row from the 128 KiB rows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two: the open trade from
[the held-writer note](2026-12-05-net-path-held-writer-asks.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release here; no cloud machine. **CI:** nothing to
fix: 47493660669 has no failed job (8 still running); 47500964775 (1f7aa274) was cancelled.

**Counted.** Each end where the writer waits and the flight exceeds the threshold was traced with the starved-peer
window arm applied. On the 200 ms asking row, 60 of 61 such ends asked only through the repair clause. They come as
one run, with a single repair per end:
- distance 0 (the end is the repair) in 59 of them;
- the window has room (445 packets) while the flight falls from 383 to 295;
- a loss is still pending (RFC 9002's loss time is set) in 59 of 60, so another repair follows.

The 128 KiB rows ask through the clause 2 and 3 times. They are isolated repairs at distance 0 or 1, with a flight of
57 to 90 packets against a 71 to 97 packet window. An ask sent since the repair never separated the two kinds, since
each repair is newer than the last ask. The window's room did not separate them either.

**Variants** (arm window, then HEAD's window; ACKs at most 754 to pass the 200 ms row's `server_acks * 4` check):

| rule at a repair end | 200 ms asking: ACKs, B/s | 128 KiB 1 MiB / 4 MiB, B/s |
|---|---|---|
| landed (v0) | 777, 1,067,081 (red); 698, 1,064,462 | 1,199,035 / 1,207,499 |
| no clause (v3) | 717, 1,070,925; 678, 1,064,204 | 1,189,491 (red) / 1,201,783 |
| repair still unacknowledged (v2) | 718, 1,070,923 | 1,193,442 (red) / 1,205,715 |
| no loss pending (v5) | 718, 1,070,923; 678, 1,064,204 | 1,197,365 / 1,207,078 |

v2 is an artefact: at distance 0 the repair is not yet recorded as sent. Over ten buffer nudges (k = 0 to 9, plus
1,200 bytes each), v5 kept the 200 ms row green at every k. The means on the arm window:
- v5: 1,066,564 B/s and 716.9 ACKs;
- v0: 1,065,085 B/s and 772.7 ACKs, red at every k.

On HEAD's window the means were 1,048,801 for v5 and 1,048,666 for v0. The held rows lose only at k 0 and 1, and
there v5 reads 0.14% and 0.03% below v0 at k 0. Each ask adds: the earlier repair is the send buffer's front, and its
ACK frees room sooner. v5 therefore does not land, by the stop rule set before the sweep. The window arm stays held
with it.

**Board.** `cerid_quic_board` runs with ACK_FREQUENCY off by default (`--ack-frequency 0`). Nothing in this item
moves the msquic gap in MiB per CPU-second, so the item closes here.

Kept in `~/cerid-track-c-build/arms/`: `2026-12-05-repair-ask-loss-pending-and-trace.diff` (the window arm, the five
variants, the trace and the nudge) and `2026-12-05-repair-ask-sweep-sw.py`.

## Next

1. CI: 47493660669's running jobs. In the first run holding 1acc2e99 and bbf7b95e: MSVC, ARM64, ASan, TSan on the new
   cases, the ring case on TSan, the board check's time on hosted public-checks, and win-debug-scalar's DX12 curve.
2. Bulk gap batch two, a lever measured on the board: the server's wakes (16 a MiB against msquic's 3.4) or the
   client's system time (0.25 against 0.14 s a GiB). Then the unbounded shape, the written ACK rule, the second 1 MiB
   run, the lossy netem and split rows.
3. This item's next arm: ask at a repair end by the room its ACK frees (the front repair and the acknowledged bytes
   behind it up to the next hole). Also the lost 200 ms row's 60 asks, seen in every variant.
4. Rotation, the other item: BBR (one in three), macOS waits, a coarse host's fair share, single-datagram loss.
   Then the startup chain's item 4 (b without the rule, a standing-queue estimator, 7.8 with the 2196 `Flow` row).
5. Carried: the jittered-host gap, SCReAM's seed 2 rows, the poll set's `WSAPoll` tail, timer cost and wake latency,
   a spurious tail drop's undo, and ACK_FREQUENCY on by default.
