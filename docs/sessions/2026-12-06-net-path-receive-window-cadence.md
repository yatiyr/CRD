# 2026-12-06: NET-PATH, a tuned receive window's update cadence holds a slow start: two arms held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two (the
[credit-held note](2026-12-06-net-path-credit-held-slow-start.md)'s Next 3). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine
change. **CI:** nothing to fix: 47602339862 has no failed job; 47609249621 (3b8910e0) was cancelled with none.

**Check written first** (`build/track-c-cautious-ratio-check.patch`, unpushed: HEAD fails it): in the deep-buffer
case's HyStart++ arms the tuned run's window over flight at the cautious start stays within 4% of the never-held
reference's. HEAD: 370,652 of 237,100 (1.56) against 193,088 of 191,360 (1.01), CUBIC and NewReno alike.

**Arm 1, a read-rise lead** after Linux's DRS (`tcp_rcv_space_adjust`, `tcp_rcvbuf_grow`, read from torvalds/linux),
capped at 4 times a round trip's read where Linux reaches 6; the 6-times form was not run (by the trace it fires once,
about 82K against 65,536 at 1,246 ms, then falls under the pace doubling). No change at all: the pace doubling holds
the window at 4 times the read or more (131,072 against 4 x 26,138), the read saturates at the link (62,101 of 62,500
at 1,499 ms) while the flight keeps doubling into the buffer, and samples taken at updates came 51 to 1,113 ms apart.
Diff: `build/track-c-read-rise-lead.diff`.

**Arm 2, quarter steps while paced under the maximum** (`step()` 4; the reach is unchanged). Gates fixed first: the
4% check, the reference unchanged, peaks within 4 MiB, waits at least 1. Result: 175,350 of 129,896 (1.35), misses;
HyStart++ on drops 76 and 99 against HEAD's 106 and 128, but HyStart++ off drops 407 and 653 against HEAD's 230 and
318 (same run's references 386 and 574); reference unchanged. Diff: `build/track-c-quarter-step.diff`.

**Cause:** the sender's usable credit falls to the window less what was read and not yet told before each update
lands, so a sender doubling each round trip meets the limit between updates whatever the window's size: the decision
is clocked by updates, not by reads (Linux re-reads at each `recvmsg`). Mirror and release tree rebuilt from HEAD.

## Next

1. CI: 47602339862 to its end (MSVC slot size, ARM64, clang-cl, ASan, TSan, tidy), then the first run holding 3b8910e0.
2. Bulk gap batch two, one batch for this item: first sweep first windows from 64 to 256 KiB on HEAD for the smallest
   that starts at 1.01 (the target, from HEAD); then a read-clocked sample (the read path given the clock, or the send
   path's tick) owing an update when the read outruns the outstanding credit, landed with the check above. If it
   misses, a dated Remaining item. Carried: a Cerid sender facing a peer that tunes one step behind still starts at
   1.56; every item of the credit-held note's Next 3, `kFlights` past 12 BDPs included.
3. ACK_FREQUENCY default: Prague's creep, BBR's larger window asking, the grid's `ack_every` arm, a board round, the CPU
   clause at msquic's ACK rate.
4. Rotation: the startup chain ([version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, every item);
   then BBR (one in three), the Windows and macOS waits, the coarse share.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
