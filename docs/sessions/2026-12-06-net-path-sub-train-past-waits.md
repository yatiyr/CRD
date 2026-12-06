# 2026-12-06: NET-PATH, a sub-train turn teaches one train past both ends' turn waits (congestion version 16)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain slot (Next 2 of the
[bottleneck-trace note](2026-12-06-net-path-turn-drain-bottleneck-trace.md)). User decision (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, debug, public-checks and clang-fuzz;
no cloud machine. **CI:** nothing to fix. 47639041061 (33110b88, macOS) is still queued; 47635552720 has no failed job;
47619381047 (0e8a5144) passed.

**Gates, from HEAD first** (one binary, arms off byte-identical to HEAD): served 500 us first slow start at or under the
50 us host's 194 (HEAD 207); 750 us served 186, unserved 130, at or under HEAD; every 1, 2 and 3 ms executor row
(`CRD_TRACE_ROW`) equal to HEAD; the executor case passing.

**Chain arm D re-measured on HEAD** (here "arm D" is the one-train floor plus a consecutive mean, not the regression
line's receive timestamps): the floor alone gives served 500 us 132, unserved 47, but the jittered 1 ms rows fall to
88.1 and 93.4 MB/s (HEAD 118.9, 117.3); the consecutive mean lifts them only to 103.9 and 103.6 and lowers the exact
rows (2 ms fits 111.7 to 103.3, 2 ms 1 MiB 117.3 to 106.1). Held.

**The join** (`build/an15.py` on the served 500 us and jittered 1 ms 1 MiB rows): on the 500 us row 752 standing heads
had a true queue of half a turn or more and 2 did not, no counted instant idled the link, and the drains read 62,560
bytes a turn (the link's 62,500); on the jittered 1 ms row 155 standing heads had under half a turn queued and 10 had
more, and the link idled on 75 of 154 counted instants. Those heads stand 0.89 to 1.92 ms over the base: both ends' waits for a turn.

**Landed, version 16:** a turn that drains a train or less teaches one train while the last head stands half a turn
past two turns over the least head RTT. A first form that required every head of the eight-turn mean to stand there
taught at 1,036 ms, after the drops began (207 kept); the current head alone teaches at 1,028 ms. Prediction, written
before the run: served 500 us 132, unserved 47, everything else byte-identical. Met: 132 and 47 (drops 164 and 69, 3
reductions each, rates 120.5 MB/s); all twelve 1 to 3 ms rows and all three 750 us rows byte-identical.
Tests: the executor loop now holds the served 500 us (exact and jittered) and served 750 us rows, plus version 15's
served 500 us host over the 50 us host's drops (teeth: 207 against 194); the unit case holds version 16 equal to 15 on
the Flow at 500 us (its trains stay one train, 64,800 to 67,200 bytes, so nothing moves) and at 2 ms.
Evidence: release crd-net-tests 1,314 passed (8 skipped); debug `[congestion]` 48 cases; the 19 guards; interop with
ngtcp2, picoquic, msquic and the board check 4 of 4; tidy clean on the three files.
The window controllers' `[.grid]` (400 rows, versions 15 and 16 in one binary) is byte-identical. The executor turns
both ends at one turn, so a peer turning coarser than this host is not yet tested (the Remaining item).

**Fuzz red found and fixed:** the congestion fuzzer's 240 s run (seed 4242) failed the window controllers' burst oracle
on HEAD too: the oracle still used version 14's burst, a millisecond of the rate under a train, where version 15 bursts
the turn's whole datagrams. The oracle now follows version 15; the input is kept as corpus entry `18700762...`; replay
of 19 inputs and seeds 4242 and 777 (240 s each, about 400,000 runs) pass.
Held: `build/track-c-sub-train-deep-arms.diff` (floor, consecutive mean, both past-wait forms, the startup-row trace).

## Next

1. CI: 47639041061's macOS lane (crd-net's first tests on Apple Clang; read the fine-wait times), then 47635552720
   and the first run holding version 16. Fix every red first.
2. The regression (first priority), as the bottleneck-trace note's Next 3: where the stamped rows' drops fall, the 1 ms
   fits row at 104.2, whether a sample sent at trains no longer than its lesson can teach; then the turn-wait bound for
   a peer without the extension, which now also bounds version 16's past-waits stand for a peer turning coarser.
3. The startup chain's other items (the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3): the
   jittered 1 ms estimator, version 12's mislabel, the in-phase tie, RFC 9002 7.8 with 2196 `Flow`, 750 us over 20 ms,
   the short cap that halves 60 Hz, 750 us 119.33, whether `fuzz_congestion` reaches the lesson.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
