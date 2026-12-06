# 2026-12-06: NET-PATH, a 60 Hz host's window runs ahead of its flight

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[version 14 guard note](2026-12-06-net-path-v14-jittered-credit-guard.md)'s Next 2, the writer's tail window). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release;
no cloud machine. **CI:** nothing to fix (47602339862 has no failed job, 3 jobs running; 47619381047 pending).

**Cause (temporary traces, removed).** The sweep's writer is served once a 60 Hz frame (both ends); its pacer sends
one train cap a turn, the writer outruns that, and the backlog counts as the reach that "would have filled the window
unpaced" (`pacer_held`, RFC 9002 7.8). The window grows every frame over a flight of about four trains: 1.55 MB over
241 KB at 1 s, 6.24 MB over 1.5 MB at the first loss, halved to 3.12 MB for the tail. Pure bulk on the same frames
grows identically (the writer is not the cause); on exact timers the writer ends at 1.04 MB over 0.41 MB. The
10 Mbit/s outlier (1.91 MB over 110 KB) has 42 drops and no reduction: all train probes, no congestion event.

**Check** (fixed from HEAD and RFC 7661 before any arm; unpushed, `build/track-c-v15-frame-host-check.patch`): at each
growth the window before it is at most twice the largest flight of the two smoothed round trips before; the run keeps
version 14's rate within 2% and drops no more. 100 Mbit/s at half the link (5 ms ACK jitter) and 10 Mbit/s at the link
(20 ms), CUBIC and NewReno. HEAD reads 4.06 and 8.80 times the bound.

**Arms as version 15, all held** (`build/track-c-v15-*.diff`; the first not kept):
- Twice the flight (Linux's rule): bound 0.88 to 0.90, drops 175 to 216 against 528 to 2,581; 72% of the rate at
  100 Mbit/s and eight cases failed. The window stalls at 118,752 bytes over 58,880, two trains of 29,440 a four-turn
  round (why two is not traced); the cap stays at 29,440 (inferred: it grows only below the rate's turn, `turn_most`).
  Corrected the same day ([trace](2026-12-06-net-path-coarse-turn-burst-floor.md)): 10 datagrams every turn, the
  burst's initial-window floor, not two trains; the cap stayed because no train reached it.
- RFC 7661's pipeACK (bytes acknowledged a round): the same stall; 12 cases failed.
- Under twice a train cap a turn over a smoothed round trip: rate 100.0 to 100.04%, drops 105 to 489; misses the
  bound (1.52 to 1.56; a lag after cap doublings is inferred), a 1 ms host fills 74% of 1 Gbit/s against 85%, and the
  60 Hz host with a 1 MiB window did not finish in 60 s.
- The version 12 cut on pacer-held rounds: not built; the outlier never reduces.

## Next

1. CI: 47602339862's last jobs, then the first finished run from d60334c5 on. Rebuild the track mirror and release
   tree from HEAD first (they hold the train-headroom arm).
2. Rotation, the other slot (the startup chain had batch 11): the Windows and macOS waits, BBR (one in three), the
   coarse share; the startup chain's phase test and arm D next time.
3. Frame-host runaway: first trace why the 118,752-byte window sends two trains in a four-turn round. The held check
   keeps its bound (HEAD's early growth reads about 1.0 of it, passing only once the cap binds); any restatement is a
   rule fixed in advance with HEAD read first. Then the data-path jitter's reductions (RFC 8985). Carried: every item
   of the earlier note's Next 2 to 4.
