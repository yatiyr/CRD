# 2026-12-06: NET-PATH, DS's lesson counts stale stands; three offline drain estimators, none clean

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[DS cap note](2026-12-06-net-path-ds-cap-not-slow-start.md)'s Next 2). User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing red (47651431097 still a
queued preflight, 47662505071 cancelled, 47664157520 pending). No engine code landed; version 13's regression is still
live on main. Held: `build/track-c-ds-instants-trace.diff` (DS's own stand per instant, app-limited events) and the
`build/track-c-ds-*.py` joins. The tree was restored and rebuilt from HEAD; the executor case passes.

**1. DS's fits-row lesson counts stale stands.** The 8 instants behind its 99,262 reading (98,624 taught at 1221
ms) acknowledged departures at 125.0 MB/s (least queue 134,112 to 369,743 bytes), but 6 of the row's 10 counted
instants hold no head of their own and count on an earlier head's stand (2.80 to 2.94 ms over the base). Three
of them acknowledged only 0.46 to 0.53 ms of departures (57,074 to 65,873 bytes) over a 1 ms gap, and the next heads
read 0.95 to 1.03 ms over (no stand): the queue ran out inside the gap, which the departure join does not see.
Offline, counting only instants with a standing head of their own gives the fits row no reading (what it needs) and
the 1 MiB row 157,328 at 1116 ms, then 149,826 and 151,163 (deduced, not run).

**2. The fits row needs no lesson; the 1 MiB row needs the cap in 125,000 to 140,000.** Pins, MB/s (drops): fits
120.0 (0) at every pin from 140,000 to 400,000; 1 MiB 118.8 (0) at 140,000, 110.3 (190) at 160,000, 105.9 (615) at
200,000, 102.5 (1,124) at 250,000, 97.2 (1,616) at 400,000.

**3. No reading arrives in time on the 1 MiB row.** DS's first past-waits instant is at 1092 ms, with 372,202 bytes
already queued and the cap at 201,664 against a turn's ~125,000: two turns from the 524,288-byte buffer, eight
counted instants from a reading. Freezing growth there cannot save it.

**4. Three offline estimators, none clean** (from the same traces): eight contiguous counted instants never occur
under DS's stand, and under HEAD's they first read 66.8 MB/s on an idle link; counting the instant after each stand
reads 106,276 on the fits row and first reads at 1110 ms (157,002) on the 1 MiB row, after the overflow; a delivery-
rate max filter (20 ms, send and ACK elapsed guard) reads 144 to 153 MB/s on the 125 MB/s link (the jittered hosts'
ACK compression) while its 90th percentile reads 105 to 125. Per the no-grind rule no fifth arm ran.

## Next

1. CI: 47651431097 and 47664157520. Fix every red first.
2. Rotation (owed next, the other slot): ACK_FREQUENCY on by default; the macOS kqueue ready set and hang-up wake.
3. Regression, a new oracle only, rule and prediction first: own-head stands (finding 1) plus a reading that
   teaches the 1 MiB row 125,000 to 140,000 before its queue overflows; gates: jittered 2 and 3 ms rows 99.3, 105.1,
   101.0, 89.6 MB/s; jittered 1 ms rows 118.9 and 117.3 with no drop; 60 Hz jittered 11.92 with at most 138 drops;
   750 us first slow start, exact rows byte-identical; then the grid and the stamped 1 ms row. Also attribute the
   trace's `A` events to the sender (`this`, time) and check the short instants against credit stalls.
4. Startup chain, carried: the jittered 1 ms estimator, version 12's mislabel, the in-phase tie, RFC 9002 7.8 with
   2196 `Flow`, 750 us over 20 ms, the short cap that halves 60 Hz, 750 us 119.33.
5. Carried: the cap band's credit resonance (the 114,000 to 116,000 flip); a standing-queue proof; the growth rule;
   the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave; random-loss
   1% and 0.01% rounds; BBR (one in three).
