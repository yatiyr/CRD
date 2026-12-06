# 2026-12-06: NET-PATH, arm D's cost is its untimed heads; arm C and a gap-weighted drain miss

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the [drain-span note](2026-12-06-net-path-drain-span-held.md).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **CI:** nothing to fix (47619381047: 3 Windows jobs running, none failed;
47633921064 pending). **No engine code landed; version 13's regression is still live on main.**

Gates fixed before any arm was read: the four phase rows (bounds 99.3, 105.1, 101.0, 89.6 MB/s), no more drops than
the exact host, and the exact hosts held at HEAD (1 ms fits 108.8, 1 ms 1 MiB 120.5, 2 ms fits 111.7, 2 ms 1 MiB 117.3).
Executor case, NewReno, 32 MiB, each arm read unstamped (st0) and stamped (st1) in one run with every lesson printed.

- **Arm D's cost, traced.** The peer's log keeps the 32 latest-received packets a frame acknowledges
  (`QuicReceiveTimestampLog::take`, ring of `kQuicMaxReceiveTimestamps`), so a train head is often untimed and
  passed as "no head": the drain kept the previous head's standing flag, counted turns that idled and taught the
  exact 1 ms 1 MiB host 111,872 bytes eight times (107.9). Clearing the flag on an untimed head (arm D2) brings that
  row to 120.0 with one lesson of 125,120. What stays is sparsity: the exact 2 ms fits host learns at 1.282 s against
  1.161 s (104.6 against 111.7), and the exact 2 ms 1 MiB host's one loss finds no drain, so its cap stays 129,536
  where HEAD cuts it to 114,816 (106.1 against 117.3). The extension alone (arm T) changes no exact row by over 0.6.
- **D2 on the jittered rows:** st0 98.2 (69 drops), 105.4 (69), 114.4, 107.0; st1 119.8, 99.4 (65), 105.7 (50),
  85.9 (48). Both arms fail at least one rate bound or the drop gate.
- **Arm C, as written** (stamped recovery, head read at the turn): st1 84.1, 84.7, 73.3, 81.1. Fails all four.
- **Arm G, the drain as bytes over the counted gaps times the turn:** the jittered rows fall to 64.7 to 70.8 (st0).
  So the counted gaps are longer than a turn: the low lesson is an idle link counted as standing, not bunched ACKs.
- **A full turn's standing threshold (unstamped, HEAD's heads):** 96.2, 97.8, 89.1, 89.3 with 0 drops and no exact
  row moved, but the jittered 1 ms fits row falls 118.9 to 111.4, a row version 13 must keep. Fails.

**Bounds:** HEAD's phase bounds, not recomputed per arm; every arm also fails the drop or kept-row gate.

**What it shows:** a head timed by the peer reads the queue only if the peer stamps it. D2 with every acknowledged
packet stamped is the next arm. A peer without the extension still leaves the jittered host's heads with a wait of
up to a turn at each end, so the held oracle cannot land on D alone.

Held: `build/track-c-receive-ts-heads-held.diff` (the arrival plumbing, arms D2, G, C, T and the full turn, the
lesson and loss trace).

## Next

1. CI: 47619381047's last 3 jobs, then 47633921064 (61c45b5a9 onward: MSVC, clang-cl, ARM64, ASan). Fix any red first.
2. Rotation (due next batch): the next other NET-PATH Remaining item with no batch since 2026-12-03.
3. The regression, after the rotation: D2 with every packet a frame acknowledges stamped (the log's cap raised past
   32 in the arm); if it fails the gates, the receive-timestamp line closes with that evidence. Then real socket
   stamps (`SO_TIMESTAMPNS`, `SIO_TIMESTAMPING`, `SO_TIMESTAMP`) and a bound on the turn wait for a peer without the
   extension. The oracle must pass in both configurations before it lands.
4. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D on arrival times; the frame-host
   note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave.
