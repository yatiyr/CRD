# 2026-12-06: NET-PATH, a coarse turn bursts its whole datagrams (congestion version 15)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[burst-floor note](2026-12-06-net-path-coarse-turn-burst-floor.md)'s Next 2). User decision (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug; no cloud machine. **CI:**
nothing to fix (47619381047 has no failed job, 14 jobs running; 47623816603 was cancelled; 47625503789 pending).

**Oracle first (e31a45b1, HEAD read before any arm).** The 1 ms NewReno row (1 Gbit/s, 20 ms, 256 KiB) is held to the
exact-timer host on the same path in the same run: 98% of its bytes, no more drops. HEAD: exact host 813 MB (65%),
2,439 drops; 1 ms host 1,099 MB (88%), 224 drops. Teeth: version 10's 996.6 us host (633 MB) and version 7 (119 MB)
fail it. Version 14's window before a growth reads 4,248/1,024 of twice the largest flight of the two smoothed RTTs
before (asserted over 1,024); the exact host reads 789.

**Landed: version 15's burst half.** A host turning every send quantum or longer bursts its turn's whole datagrams
though they are under a train (version 14: a millisecond of the rate, floored at the initial window). A new unit case
holds six turns on both controllers (a 60 Hz turn at 2.5 MB/s: 40,800 bytes, version 14 12,000); on HEAD's engine 4 of
its 72 assertions fail. Grid against HEAD: 16 rows move, all 60 Hz rows at 20 ms, each up 0.3 to 1.2 points with
the same drops. `[congestion],[net-path],[quic-connection]` 465 cases and the whole crd-net-tests (1,322) pass on
release; `[congestion]` on debug.

**Held: the twice-the-flight growth rule** (`build/track-c-v15-growth-rule-held.diff`, the frame-host check with it).
Grid against HEAD: 79 rows move; drops fall on 59 (881 to 369 on 60 Hz 512 KiB rows) and rise on 6, and five rows'
rates fall over 2%:

| row (one way, turn, queue) | HEAD | rule |
| --- | --- | --- |
| NewReno 100 Mbit/s, 10 ms, 1 ms, 64 KiB | 89.9 | 87.5 |
| NewReno 100 Mbit/s, 20 ms, 1 ms, 128 KiB | 92.9 | 84.1 |
| NewReno 100 Mbit/s, 20 ms, 1 ms, 256 KiB | 94.6 | 92.0 |
| NewReno 1 Gbit/s, 10 ms, 1 ms, 256 KiB | 88.0 | 66.3 |
| CUBIC 100 Mbit/s, 0.1 ms, 60 Hz, 256 KiB | 90.1 | 84.3 |

The 1 ms 1 Gbit/s row passes the new oracle under the rule (829 MB, 102% of the exact host, 209 drops), but its
window reads 1,080/1,024: the metric samples the flight after each ACK frame, under the peak the rule reads on send.

## Next

1. CI: 47619381047's last jobs, then the first finished run holding 61c45b5a9 (the AFD wait: MSVC, clang-cl, ARM64,
   ASan) and this push (version 15). Fix any red first.
2. Rotation (due, the other slot): the next NET-PATH Remaining item with no batch since 2026-12-03 (the macOS
   sub-millisecond waits, the coarse share, the single-datagram-loss link), or BBR within one in three.
3. Growth rule, next bulk-gap turn: window-over-flight evidence for each row above (CUBIC's 60 Hz row is a different
   path from NewReno's halving), the metric read from the flight before each ACK frame (HEAD first), and a gate
   without the quantum cliff that does not read the rate the rule lowers. Then the data-path jitter's reductions.
4. Carried: the startup chain (phase test, arm D); the frame-host note's Next 3; the version 14 guard note's Next 2-4.
