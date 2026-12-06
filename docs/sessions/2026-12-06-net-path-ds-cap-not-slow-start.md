# 2026-12-06: NET-PATH, the jittered 1 ms rows need the cap held at the link, not slow start ended

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[fuzz note](2026-12-06-net-path-fuzz-reaches-lesson.md)'s Next 2). User decisions (2026-11-01): "approve the downloads
we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing red (47651431097 queued, 47662505071
pending). No engine code landed; version 13's regression is still live on main.

**The planned arm was not run: a trace rules it out.** A per-round trace (held, `build/track-c-ds-rounds-trace.diff`)
of HEAD and DS on the jittered 1 ms rows: HEAD's first slow start never ends on either row (all 104 and 107 rounds in
SlowStart, no threshold set, no reduction; the window ends at 1.56 and 1.73 MB, past what the credit lets fly). The lesson at 1069 ms ends nothing;
it cuts the train cap (129,536 to 107,456), which then grows a datagram every four rounds (126,592 by 246 ms) with no
drop. Under DS the cap grows on (161,920 at 76 ms, 201,664, 251,712): the 1 MiB row overflows the 524,288-byte buffer
at 112 ms before any past-waits reading (its first at 116 ms), and the window that fits takes one at 1221 ms, 98,624,
which holds it to 98.9 MB/s. Since the credit, not the window, bounds the flight, ending slow start would move
neither row (deduced, not run): the cap is the lever.

**Measured:** HEAD's 1 ms lesson read 107,824 over counted instants averaging 1,249 us apart, 86.3 MB/s on a 125 MB/s
link: sender-limited, as the 2 and 3 ms rows' lessons were. A reading's ACK instants average 1.12 to 1.75 ms apart
there, not one a turn. **Pinned cap on the 1 ms rows** (fits, 1 MiB; MB/s, no drop at any pin): 100,000: 93.2, 96.5;
110,000: 105.9, 106.0; 115,000: 111.3, 111.8; 120,000: 115.8, 115.6; 125,000: 120.1, 116.8; 130,000: 120.0, 117.9.
They need a cap at the link's turn (125,000 or more, HEAD's 118.9 and 117.3), and the
[drain edges note](2026-12-06-net-path-drain-edges-traced.md)'s sweep has jittered 3 ms fits at 95.0 there (gate 101.0)
until 250,000, where DS's growing cap overflows the 1 MiB row (251,712 at 109 ms, 33 drops). So no single cap
meets both: the 3 ms rows need no lesson (DS); the 1 ms rows need a cap at the link's turn before the 1 MiB row's
queue overflows, and the window that fits needs no lesson under it (130,000 pinned: 120.0, no drop).

## Next

1. CI: 47651431097 and 47662505071. Fix every red first.
2. Regression, rule and prediction committed first: first re-derive DS's counted instants under its own stand (this
   batch's instant attribution used HEAD's flag). Then DS whose past-waits lesson the cap cannot outrun (growth past
   a train waits while heads stand past the waits, or the reading completes at its instant) AND whose value is the
   link's turn: arriving sooner with the fits row's 98,624 fails its gate (a 100,000 pin reads 93.2). Check the 1 MiB
   row's queue against the buffer turn by turn; then the 60 Hz jittered row, the grid and the stamped 1 ms row.
3. Rotation (next: another item): ACK_FREQUENCY on by default; the macOS kqueue ready set and hang-up wake.
4. Startup chain, carried: the jittered 1 ms estimator, version 12's mislabel, the in-phase tie, RFC 9002 7.8 with
   2196 `Flow`, 750 us over 20 ms, the short cap that halves 60 Hz, 750 us 119.33.
5. Carried: the cap band's credit resonance (the 114,000 to 116,000 flip); a standing-queue proof; the growth rule;
   the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave; random-loss
   1% and 0.01% rounds; BBR (one in three).
