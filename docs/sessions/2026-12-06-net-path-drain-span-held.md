# 2026-12-06: NET-PATH, no reading of the drain's span separates a turn's phase from a queue

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the [arrival-stamps note](2026-12-06-net-path-arrival-stamps-held.md).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **CI:** nothing to fix (47619381047: 4 Windows jobs running, none failed;
47631701786 pending). **No engine code landed; version 13's regression is still live on main.** Neither remedy the
operator named is reachable: the 2 ms rows' 0 drops are the same under-read drain that costs their rate.

Executor case, NewReno, 32 MiB; MB/s of the jittered 1 ms host on the 2 ms fits, 2 ms 1 MiB, 3 ms fits and 3 ms 1 MiB
rows (held bounds 99.3, 105.1, 101.0, 89.6). HEAD 91.8, 90.4, 82.1, 81.8 (0 drops); version 12 98.2, 99.6, 113.4,
106.9 (69, 69, 0, 0 drops; the exact host drops 67, 18, 0, 0).

- **Arm R, a lesson only after the heads rose half a turn within the standing run:** 91.3, 91.6, 82.1, 81.8. The
  heads' excess on these rows steps between one and two turns (0.89 to 1.92 ms, a wait at both ends), so the rise
  passes; it cost the exact hosts (1 ms fits 108.8 to 105.3, 1 ms 1 MiB 120.5 to 119.7, 2 ms fits 111.7 to 103.3).
- **Arm P, no lesson at or over the proven length:** 91.8, 90.4, 102.6, 102.2 with the 750 us host's first slow
  start at 130 drops, but version 13's unit case fails for CUBIC (6 and 8 reductions at 1 ms and 750 us against
  version 12's 10). A steady real queue re-teaches its drain with the same signature (drain = proven, a probe one
  datagram over it: 124,800 and 93,600 on the Flow, 92,736 on the 750 us executor host), which is the correct hold.
- **Trace (the cap and the longest train acknowledged each counted turn):** the 2 ms rows' first lesson, 80,960,
  reads turns that acknowledged mostly 64,768-byte trains sent before the cap reached 129,536 (the sender's own old
  length, not the link); the 3 ms rows then re-teach 85,376 every probe. The 1 ms jittered rows' lesson (107,456)
  reads a span of the same mix, and version 12 loses them: 100.6 against 118.9 MB/s where the window fits, 53 drops
  against 0 at 1 MiB.

**Why the fallback fails:** withholding the lesson restores version 12's rates but its 69 drops on both 2 ms rows,
over the exact host's 67 and 18, and the 1 ms jittered rows' loss; version 12 also misses both 2 ms rate bounds. The
jittered host's 0 drops there come from never filling the link (80,960 bytes a turn of 125,000).

Held: `build/track-c-drain-span-probe.diff` (arms R and P, the cap and longest-train trace, the phase rows).

## Next

1. CI: 47619381047's last 4 jobs, then the first finished run holding 61c45b5a9 onward. Fix any red first.
2. The regression: a head timed free of the turn (arm D, the peer's receive timestamps, clears the four bounds),
   first its cost on the exact 1 ms 1 MiB host (119.9 to 107.9) traced; then arm C as written. The held oracle lands
   only with the fix. Operator decision asked: the 2 ms rows' 0 drops are the under-use, not a gain to keep.
3. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D on arrival times; the frame-host
   note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave.
