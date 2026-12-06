# 2026-12-06: NET-PATH, what ends a jittered host's turns: the cap on 2 ms, the peer's credit on 3 ms

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[kqueue note](2026-12-06-net-path-macos-kqueue-ready-set.md)'s Next 2). User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to read: 47668094613 and
47651431097 are queued preflights, 47665208611 and the first dispatch 47667509389 were cancelled before any job ran.
No engine code landed; version 13's regression is still live on main. Held: `build/track-c-turn-ends-trace.diff`
(`CRD_TURNS`: what ended each send instant, both credits; `U`: the receiver's steps). The tree and the release tree were rebuilt from HEAD; the executor
case passes.

**1. No lesson arm qualifies (offline, the DS traces).** Over the 1 MiB row's busy span (92 to 112 ms) every ACK
instant together reads the link, 125.1 MB/s; instants picked by their own head's past-waits stand read 116.7, and
other picks scatter from 59.8 to 138. TurnDrain's mean per ACK instant over-reads a turn because instants come
1.37 ms apart on a 1 ms host. A rate times the measured turn (0.95 to 0.98 ms) gives 119,000 to 122,000, under
the 125,000 pin's 116.8 MB/s on the 1 MiB row (gate 117.3), which needs 130,000 to 140,000. So no arm ran.

**2. What ends each turn (pinned caps; MB/s, drops; turns after the first 50 ms).**
- At 125,000 every jittered row but one meets its gate: 2 ms fits 120.2 (gate 99.3), 2 ms 1 MiB 120.1 (105.1),
  3 ms 1 MiB 109.1 (89.6), all without drops; HEAD reads 91.8, 90.4 and 81.8. On both 2 ms rows 263 of 264 turns end
  on the burst at 1.00 ms gaps.
- 3 ms fits: HEAD 82.1 (0), with 458 of 459 turns ending on the burst (mean 75,291) and no gap of 1.5 ms or more.
  Pinned at 125,000 it reads 95.0 (gate 101.0); at 250,000, 113.4 with 38 drops.
- 1 MiB at 1 ms: 116.8 at 125,000 and 117.9 at 130,000.
- Exact 3 ms fits: 118.2 (0), all gaps 1.00 ms.

**3. The 3 ms fits row stalls on stream credit (traced).** At 125,000, 23 sends come 3.0 to 4.0 ms after the one
before. Each follows a turn that ended with its stream's credit at 0 while data waited (for example 207,307 bytes
unsent, 871 KB in flight, the connection's credit 2.3 MB). The other 27 turns that ended with nothing to send were
the writer's, and no gap followed them. All 23 resuming turns end on the burst. The receiver's window sits at its
1,274,240-byte maximum, updated in eighth steps when paced (70) and half steps otherwise (39). So the lever there
is the receiver's stream credit, which runs out about 400 KB short of the window, not the cap.

## Next

1. CI: 47668094613's macOS lane (the kqueue set's first run), then 47651431097. Fix every red first.
2. Regression, a new oracle only, rule and prediction first. First, why the 3 ms fits row's stream credit runs out
   about 400 KB short of the window: the step and the lead it keeps against a jittered sender (the "receive window
   tuned to the path" item), with exact rows byte-identical. Then a lesson for the 2 ms rows and the 3 ms 1 MiB row,
   which meet their gates at the link's turn: the span rate over every instant of a proven-busy span. The 1 MiB 1 ms
   row needs 130,000 to 140,000, and the DS note's timing still holds there (no reading before its overflow).
   Gates are as in the DS note's Next 3. Then the grid, the stamped 1 ms row, the trace's `A` events attributed to
   the sender, and the DS trace's three short instants checked against credit stalls.
3. ACK_FREQUENCY default (the kqueue note's Next 3, unchanged); startup chain and the DS note's Next 4-5, carried as
   listed there (BBR one in three).
