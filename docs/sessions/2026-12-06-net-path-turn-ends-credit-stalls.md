# 2026-12-06: NET-PATH, what ends a jittered host's turns: the cap on 2 ms, the peer's credit on 3 ms

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[kqueue note](2026-12-06-net-path-macos-kqueue-ready-set.md)'s Next 2). User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to read: 47668094613 and
47651431097 are queued preflights, 47665208611 and the first dispatch 47667509389 were cancelled before any job ran.
No engine code landed; version 13's regression is still live on main. Held: `build/track-c-turn-ends-trace.diff`
(`CRD_TURNS`: per send instant, what ended it). The tree and the release tree were rebuilt from HEAD; the executor
case passes.

**1. No lesson arm qualifies (offline, the DS traces).** Over the 1 MiB row's busy span (92 to 112 ms) every ACK
instant together reads the link, 125.1 MB/s; instants picked by their own head's past-waits stand read 116.7, and
other picks scatter from 59.8 to 138. TurnDrain's mean per ACK instant over-reads a turn because instants come
1.37 ms apart on a 1 ms host. A rate times the measured turn (0.95 to 0.98 ms) gives 119,000 to 122,000, which
the pins put at or under 115.8 MB/s on the 1 MiB row against its 117.3 gate. So no arm ran.

**2. What ends each turn (pinned caps; MB/s, drops; turns after the first 50 ms).**
- 2 ms fits: HEAD 91.8 (0). Pinned at 125,000 it reads 120.2 (0) against the 99.3 gate. 263 of 264 turns end on
  the burst at 1.00 ms gaps, so these rows need only a lesson at the link's turn.
- 3 ms fits, HEAD: 82.1 (0). 458 of 459 turns end on the burst at HEAD's lesson (75,291), with no gap of 1.5 ms or
  more: the cap alone holds it.
- 3 ms fits, pinned 125,000: 95.0 (0). Its 23 sends at 1.5 ms or more apart (3.0 to 4.0 ms) each follow a turn the
  peer's credit ended, with 806 to 960 KB in flight under a 1.27 MB window.
- 3 ms fits, pinned 250,000: 113.4 (38 drops). 33 such gaps, all after credit ends.
- 1 MiB at 1 ms: 116.8 at 125,000 and 117.9 at 130,000, with 238 of 254 turns ending on the burst.
- Exact 3 ms fits: 118.2 (0). Gaps are all 1.00 ms and 202 of 338 turns end on credit with no stall.

The 3 ms rows' need for 250,000 is therefore not a late turn's clipped excess: jitter moves sends only 5%. It is the
receiver's credit lagging (eighth steps plus a one-way delay: about 375 + 159 KB of the 1.27 MB window) as jitter
lets the queue grow. A cap at the link's turn cannot meet 101.0 there, and a longer cap overflows.

## Next

1. CI: 47668094613's macOS lane (the kqueue set's first run), then 47651431097. Fix every red first.
2. Regression, a new oracle only, rule and prediction first: the 3 ms credit stall's lever on the receiver (credit
   step and lead against a jittered sender, the "receive window tuned to the path" item), proven on exact rows
   byte-identical; then a lesson at the link's turn for the 2 ms and 1 MiB rows (span rate over all instants of a
   proven-busy span, with an own-head stand at both ends). Gates are as the DS note's Next 3. Then the grid, the
   stamped 1 ms row, and the trace's `A` events attributed to the sender.
3. ACK_FREQUENCY default (the kqueue note's Next 3, unchanged); startup chain and the DS note's Next 4-5, carried as
   listed there (BBR one in three).
