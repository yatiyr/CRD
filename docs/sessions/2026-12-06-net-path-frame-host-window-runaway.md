# 2026-12-06: NET-PATH, a 60 Hz host's window runs ahead of its flight

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[version 14 guard note](2026-12-06-net-path-v14-jittered-credit-guard.md)'s Next 2, the writer's tail window). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release;
no cloud machine. **CI:** nothing to fix (47602339862 has no failed job, 3 jobs running; 47619381047 pending).

**Cause (temporary traces, removed).** The sweep's writer is served once a 60 Hz frame (both ends). Its pacer sends
one train cap a turn, the writer outruns that from the first frame, and the backlog behind the trains counts as the
reach that "would have filled the window unpaced" (`pacer_held`, RFC 9002 section 7.8). So the window grows every
frame while the flight stays near four trains: 1.55 MB over 241 KB at 1 s, and 6.24 MB over 1.5 MB at the first loss,
which halves it to 3.12 MB for the tail. **Controls:** pure bulk on the same frames grows identically, so the writer is
not the cause; the writer on exact timers ends at 1.04 MB over 0.41 MB. The 10 Mbit/s outlier (1.91 MB over 110 KB)
has 42 drops and **no reduction**: all are train probes, which are no congestion event.

**Check (bounds fixed from HEAD and RFC 7661 before any arm, kept unpushed in
`build/track-c-v15-frame-host-check.patch`).** Whenever the window grows, the window before it is at most twice the
largest flight in the two smoothed round trips before. The whole run must also keep version 14's rate within 2%, with
no more drops. Rows: 100 Mbit/s at half the link with 5 ms ACK jitter, and 10 Mbit/s at the link with 20 ms, each with
CUBIC and NewReno. HEAD reads 4.06 and 8.80 times the bound.

**Arms, each as version 15, all held** (diffs in `build/track-c-v15-*.diff`; the first was not kept):
- **Flight watch** (Linux's twice-the-largest-flight rule): bound met (0.88 to 0.90), drops 175 to 216 in the rows
  read against 528 to 2,581. But rate fell to 72% at 100 Mbit/s, and eight cases failed. A frame-served pacer carries
  half the window a round, so the window stalls at 118,752 bytes over 58,880, and the train cap stays at 29,440: it
  grows only below what the rate brings a turn.
- **pipeACK** (RFC 7661, bytes acknowledged a round): the same stall; 12 cases failed.
- **Train headroom** (the window grows only below twice one train cap a turn over a smoothed round trip): rate 100.0
  to 100.04%, drops 105 to 489 against 528 to 2,581. But it misses the fixed bound (1.52 to 1.56, lag after the train
  cap doubles). A 1 ms host fills only 74% of 1 Gbit/s against 85%, and the 60 Hz frame host with a 1 MiB window did
  not finish in 60 s.

**Cut-side fix (extending the version 12 cut to pacer-held rounds):** not built; it cannot reach the 10 Mbit/s
outlier, which never reduces.

## Next

1. CI: 47602339862's last 3 jobs, then the first finished run holding d60334c5 onward. Rebuild the track mirror and
   release tree from HEAD (they hold the train-headroom arm) before any run.
2. Rotation (due after two bulk-gap batches): the startup chain's phase test and arm D, the version 13 note's Next 3.
3. The frame host's runaway: a rule that holds growth to what the pacer's turn carries without the 1 ms and 60 Hz
   cases' rate loss. The train cap and the window must grow together, not one driving the other. Then the data-path
   jitter's reductions against RFC 8985. Carried, every item of the earlier note's Next 2 to 4.
