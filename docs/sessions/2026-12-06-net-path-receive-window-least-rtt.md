# 2026-12-06: NET-PATH, a receive window timed by the least RTT: the queue loop shown, the arm held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two: the receive window tuned to the path (the
[credit-queue note](2026-12-06-net-path-lossless-credit-queue.md)'s Next 2). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and Windows win-debug; no
cloud machine; no engine change landed. **CI:** nothing to fix (47583801356 has no failed job, 3 running; 47598512134,
holding 35bbe059, is pending). Locally, MSVC win-debug builds `congestion.cpp` with version 13 (its slot asserts are
compile-time) and passes `[congestion]`, 46 cases.

**Rule read first.** `take_update` doubles while half-window updates come within two smoothed RTTs. msquic's
`QuicStreamOnBytesDelivered` (pinned 2.6.4, `stream_recv.c`) doubles while a quarter window drains within one smoothed
RTT and does not tune the connection window. Both time growth by an RTT that holds the bottleneck's queue.

**The window follows the queue, simulated** (new case, 10 Mbit/s, 50 ms, buffer of 8 path BDPs, window 16 KiB
tunable to 16 MiB, CUBIC and NewReno, HyStart++ on and off). Bounds written from the least-RTT mechanism before the arm
ran: peak under 8 times the path's bytes, at least 3.6 times, 0 drops, rate at least 90%. HEAD: peak 2 MiB (33.5
times) in all four rows, closing RTT 296 to 391 ms, 106 to 318 drops (the controller filled the buffer: by
arithmetic, credit state not traced), 95.7 to 104.7% of the link. Arm (the connection passes `min_ns` once sampled):
peak 256 KiB, 110 ms, 0 drops, 96.1%, as predicted.

**Arm held: it fails three existing cases** (release `~[.]`: 1,303 of 1,314 passed, 8 skipped).
1. The executor case's 1 ms rows (97.0% and 93.3% of 1.5 trains a turn), its 64 KiB 500 us row (27.02 MB/s, no
   longer 10% over version 10's 26.99) and `a path dark for long` (5 timeouts on each path, probe bytes 1,362 over
   1,152). Cause: the same pace flag sets `step()`, the eighth updates of a window at its maximum, and these windows
   are fixed. Proven by a second arm, least RTT below the maximum and smoothed at it: all three pass.
2. The ACK frequency case's 100 ms row (asked 97.7% of plain against 98%; the second arm fails it too). Its 1 MiB first
   window covers four least round trips, so (inferred from end windows) it grows only when a repair releases a burst:
   plain 4 MiB, asked 2 MiB, HEAD 4 MiB both. Its comment records that repairs behind the controller's 400 ms queue
   need the larger credit, which the least RTT alone cannot see.

Both diffs (case, arm, QMux's least ping RTT, env-gated second arm) are in `build/track-c-minrtt-*.diff`.

## Next

1. CI: 47598512134 (35bbe059), MSVC, ARM64, clang-cl, ASan, TSan and tidy; then 47583801356's last 3 jobs.
2. Bulk gap batch two (its turn): first a HEAD trace of whether the sender sat on credit on both rows (if neither, the
   question is how far a window should cap a peer's queue); the case restated against a same-run fixed-window
   reference, HEAD recorded, before any arm (growth must pay, or a repair's run not counted as pace). Then the
   credit-queue note's Next 2 items: crd-net's 77 to 79 MiB/s against msquic's 84 at 1 Gbit/s, the 2 MiB no-offload
   miss, the jittered onset at 0.97 ms, SCReAM's low mode, the repair row from 108 KiB, the 0.95 ms fits row's 68
   drops, the written-ACK arm against the fixed bounds (its gates and flag deleted), a lost-report case only the ride
   repairs; carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
3. The startup chain, carried from the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, every item.
4. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
5. Rotation, other item: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
