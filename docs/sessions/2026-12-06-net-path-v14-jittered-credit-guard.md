# 2026-12-06: NET-PATH, version 14 keeps version 13's rate under jittered ACK frames

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two (the
[version 14 note](2026-12-06-net-path-css-resume-after-credit-wait.md)'s Next 2). User decision (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, debug and public-checks, Windows
win-debug; no cloud machine. **CI:** nothing to fix (47602339862 has no failed job, 3 running; 47616174089 cancelled).

**Sweeps on HEAD** (temporary, removed; `build/track-c-v14-*`): the Pair's 50 ms round trip into a one-BDP buffer at
10 and 100 Mbit/s, 5 or 20 ms of jitter on the ACK path or both, CUBIC and NewReno, version 13 against 14 per seed.
- A receive window tuned from 16 KiB: version 13 resumes slow start from a credit-held round in 13 of 48 runs, version
  14 in none, keeping 99.85 to 101.4% of 13's rate; no run drops more at 14.
- A 60 Hz writer at half or all of the link for 3 s, with a first burst of up to two BDPs or none, then an 8 MiB tail:
  none of 144 runs entered the cautious phase before the tail, so none reaches the changed branch (14 reads as 13).
  The application's run-out and the credit's reach the controller through one call (`quic_connection.cpp`: nothing
  waiting to send), so the credit rows hold the branch for both.

**Landed** (`test_quic_congestion.cpp`): "a sender its tuned receive window holds over a path whose ACK frames are
jittered keeps version 13's rate at version 14 and drops no more, in the same run": six rows (10 Mbit/s seeds 0 and
7, 100 Mbit/s seed 14; CUBIC and NewReno), 20 ms of ACK jitter. The bound is the standing two-run 2% of version 13's
rate and no more drops; both versions were read in one sweep before it was written. Teeth: version 13 resumes 1 or 2
times in each row, 14 never. Rates 99.85 to 100.6%; drops CUBIC 66/28 against 70/62, NewReno 53/25 against 53/39,
100 Mbit/s 45 against 178 and 163. MSVC win-debug reads every row byte for byte as GCC release.

**Fixture:** `Net::kFlights` 512 to 4,096 (the carried item; every `Net` is heap-made). The deep-buffer case's 12 and
16 BDPs now run: the tuned start stays 1.563 times its flight (reference 1.009), drops 57/49 and 0/0, rate 97.5 to
98.3% of the reference; 8 BDPs reproduce HEAD (128/106).

**Found (dated Remaining, causes not traced):** with 20 ms of jitter on the data path too, 100 Mbit/s runs reduce 68
to 129 times with no drop and read 2.1 to 2.7 of 12.5 MB/s. The writer hands its tail a 3.1 to 5.8 MB window on a
1.25 MB path at 100 Mbit/s (455 to 933 drops), and at 10 Mbit/s at the link's rate with 20 ms of ACK jitter a 1.9 MB
window on a 125 KB path (1,623 and 2,581 drops).

**Evidence:** release crd-net-tests 1,307 passed, 8 skipped; debug `[congestion]`, `[quic-connection]`, `[net-path]`
455 passed; win-debug `[quic-connection]` 216 passed; CTest guards 19 of 19; LLVM 22 tidy on the test file clean.

## Next

1. CI: 47602339862's last jobs, then the first run holding d60334c5 onward (MSVC, ARM64, clang-cl, ASan, TSan, tidy).
2. Bulk gap batch two: the writer's tail window (RFC 7661 against a per-datagram flight watch), then the data-path
   jitter's reductions (which threshold declares them, against RFC 8985). Carried: the 16 KiB row's 1.56 (a sender-side
   view of RFC 9002 7.8's half-window rule); a writer in the cautious phase when it runs dry; the credit-held note's
   Next 3 (crd-net 77 to 79 against msquic's 84 MiB/s, the 2 MiB no-offload miss, the jittered onset at 0.97 ms,
   SCReAM's low mode, the repair row from 108 KiB, the 0.95 ms fits row's drops, the written-ACK arm, a lost-report
   case, HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4).
3. ACK_FREQUENCY default: Prague's creep, BBR's window asking, the `ack_every` arm, a board round, the CPU clause.
4. Rotation (after batch two): the Windows and macOS waits, BBR (one in three), the coarse share; the startup chain's
   phase test and arm D, and the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, every item.
   NET-DEBUG: per-cause blocked time as msquic's statistics report it.
