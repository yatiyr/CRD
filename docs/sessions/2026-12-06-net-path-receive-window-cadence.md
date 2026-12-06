# 2026-12-06: NET-PATH, a tuned receive window's update cadence holds a slow start: two arms held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two: the
[credit-held note](2026-12-06-net-path-credit-held-slow-start.md)'s Next 3, a receive window that keeps ahead of the
peer's slow start. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY
DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change landed. **CI:** nothing to fix: 47602339862
(101d2f15) has no failed job, 17 jobs running; 47609249621 (3b8910e0) is pending.

**Check written first** (kept as `build/track-c-cautious-ratio-check.patch`, not pushed: HEAD fails it): in the deep-buffer
case's HyStart++ arms the tuned run's window over flight at the cautious phase's start stays within 4% of the
never-held reference's (an unheld sender's window is its flight and a few datagrams). HEAD: 370,652 of 237,100 (1.56)
against 193,088 of 191,360 (1.01), CUBIC and NewReno alike.

**Arm 1, Linux's DRS rise read** (`tcp_rcv_space_adjust`/`tcp_rcvbuf_grow`, read from torvalds/linux master): a round
trip's read sampled at each update, the window led to twice it raised by its rise (at most 4 times). No change at all:
the pace doubling already holds the window at 4 times a round trip's read or more (131,072 against 4 x 26,138; 262,144
against 4 x 43,061), the read saturates at the link (62,101 of 62,500 a 50 ms round trip at 1,499 ms) while the flight
keeps doubling into the buffer, and samples taken at updates came 51 to 1,113 ms apart. The window's size is not the
lag. Diff: `build/track-c-read-rise-lead.diff`.

**Arm 2, quarter steps while paced under the maximum** (`step()` 4; the pace test scales with it, so the reach is
unchanged). Gates fixed first: the 4% check, the reference unchanged, peaks within 4 MiB, waits at least 1. Result:
175,350 of 129,896 (1.35), 76 and 99 drops against 106 and 128, waits 11 and 13, peak 2 MiB, reference unchanged
(193,088 of 191,360, drops 2 and 4): it misses the check. Diff: `build/track-c-quarter-step.diff`.

**Cause, from both:** with updates each half (or quarter) window read the sender's usable credit falls to the window
less what was read and not yet told before each update lands, so a sender doubling every round trip meets the limit
between updates whatever the window's size; the decision is clocked by updates, not by reads (Linux re-reads each
`recvmsg`). The WSL mirror and release tree were rebuilt from HEAD after the arms.

## Next

1. CI: 47602339862 to its end (MSVC slot size, ARM64, clang-cl, ASan, TSan, tidy), then 47609249621 (3b8910e0).
2. Bulk gap batch two: the window decided by reads, not updates: a read-clocked round-trip sample (the stream set's
   read path given the clock, or the send path's per-packet tick) that owes an update when the read rises past what
   the outstanding credit covers; land the check above with it. A Cerid sender facing a peer that tunes one step
   behind still starts at 1.56 (carried). Then every carried item of the credit-held note's Next 3, `kFlights` past
   12 BDPs included.
3. ACK_FREQUENCY default: Prague's creep per cycle and whether it moves with the client packets' bytes; BBR's larger
   window asking; the grid's `ack_every` arm; a `--ack-frequency` board round; the CPU clause at msquic's ACK rate.
4. Rotation (next: the startup chain, every item of the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s
   Next 3); then BBR (one in three), the Windows and macOS waits, the coarse share.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
