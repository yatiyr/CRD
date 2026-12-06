# 2026-12-06: NET-PATH, a coarse turn under a train bursts the initial window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two (the
[frame-host note](2026-12-06-net-path-frame-host-window-runaway.md)'s Next 3: why its 118,752-byte window stalls).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **CI:** nothing to fix (47619381047 has no failed job, 18 jobs running;
47623816603, holding 61c45b5a9, pending). No engine code landed.

**Cause (test-only per-frame trace, removed; `build/track-c-v15-frame-trace.txt`).** The stall is not two trains a
round: the host sends 10 datagrams (14,720 bytes) every 60 Hz turn, 58,880 a four-turn round. `turn_burst` takes the
turn's whole reach only once it passes a train (64,768); under that it bursts a millisecond of the rate (2,226 bytes),
floored at the initial window, and the pacer's credit is capped there. At 118,752 bytes the turn earns 37,110 and
throws 22,390 away. Version 14's window grows past it (pacer held), the cause of the runaway; at about 457 KB the reach
passes a train and the burst becomes the train cap (29,440), which then grows. The cap sat at 29,440 because no train
reached it.

**Arm as version 15, held** (`build/track-c-v15-coarse-burst-flight.diff`, with the held check):
- A turn of a send quantum or longer bursts its whole reach under a train; and on such a host a round the window held
  no send grows it only while a flight of the round or the one before reached half of it (Linux's rule).
- The frame-host check (bounds fixed before this arm) passes on all four rows: worst window 1,001 and 991 of 1,024 of
  twice the flight (HEAD 4,158 and 9,015), rate 99.8 to 100.5% of version 14's, drops 370, 277, 674, 451 against 918,
  528, 2,581, 1,623. Either half alone fails it (burst alone: 4,064 and 8,251; growth rule alone: 72 to 97% of the
  rate).
- Ungated growth rule (every host): 22 assertions fail in `[congestion]` and the 64 KiB 500 us case (27.0 against
  32.8 MB/s): the honest window no longer reads that turn as coarse.
- Gated as above: 1 failure in `[congestion],[net-path],[quic-connection]` (464 cases). The 1 ms host at 1 Gbit/s,
  256 KiB, 10 ms, NewReno moves 66% of the link against the row's 85% (`build/track-c-v15-1ms-trace.txt`):

| 10 s, NewReno, 1 Gbit/s, 20 ms, 256 KiB | version 14 | version 15 |
| --- | --- | --- |
| 1 ms turns | 87%, 224 drops, 3 cuts (window 9.0 MB over a 1.4 MB flight at 0.4 s) | 66%, 209, 2 |
| exact timers | 65%, 2,439 drops, 2 cuts | 65%, 2,439, 2 |
| 996.6 us turns (5% early) | 86%, 237, 3 | 86%, 237, 3 (gate off) |

  The version 15 window is the flight (3.0 MB at the first loss, BDP plus queue 2.89 MB); its second cut follows
  NewReno's own growth past the queue, the cap one to two datagrams over a turn's drain. Version 14's 87% rests on a
  window three times its flight absorbing both halvings; the exact-timer host reads 65% under either version.

## Next

1. CI: 47619381047's last jobs, then 47623816603 (61c45b5a9: the AFD wait on MSVC, clang-cl, ARM64, ASan). Fix any red.
2. Bulk gap batch two: land the arm with (a) an in-run reference bound for the 1 ms row stated before any arm runs,
   HEAD read first (for example the exact-timer host on the same path in the same run), and (b) a gate without the
   quantum cliff (`congestion_turn_coarse`, which reads the 996.6 us host coarse); unit `Trains` cases with teeth for
   both halves, and every lane. Then the data-path jitter's reductions (RFC 8985).
3. Rotation: the startup chain (its phase test and arm D); the macOS waits; BBR within one in three; the coarse share.
   Carried: the frame-host note's Next 3 and the version 14 guard note's Next 2 to 4.
