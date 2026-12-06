# 2026-12-06: NET-PATH, a credit wait no longer resumes HyStart++'s slow start (congestion interface version 14)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[cadence note](2026-12-06-net-path-receive-window-cadence.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release, debug, public-checks and clang-fuzz; no cloud machine. **CI:** nothing to fix (47602339862 has
no failed job, 11 still running; 47610860759 cancelled).

**HEAD sweep** (deep-buffer case, HyStart++ on, CUBIC and NewReno alike): the cautious-start check (within 4% of
the reference's 1.009) first passes at a 224 KiB first window (1.034); 240 KiB starts at 1.006. 160 to 208 KiB miss
it (1.13 to 1.40) yet drop 0 to 12 (reference 2 to 4). 112, 128 and 144 KiB resumed slow start from the cautious
phase 1, 1 and 2 times and dropped 40/59, 63/83 and 212/295 (NewReno/CUBIC).

**Arm 1, held: a read-paced early update** (gates in `build/track-c-rw-gates.txt`, diff in
`build/track-c-read-paced-early-update.diff`): an update each eighth read while the peer's held credit is under two
round trips at the last measured pace. It seldom fires (16 to 19 updates against 17): after a doubling the credit is
ample in bytes, and the hold sits in an update's travel time. 1.56 unchanged; HyStart++ off 333/232 against 318/230.

**Arm 2, landed (d60334c5): version 14**, held to its own two gates fixed before it ran (HyStart++-off runs unchanged;
the resuming rows resume never, no row's drops above HEAD's). RFC 9406 section 4.3 resumes slow start when a cautious
round's least RTT falls under the baseline; a round whose data ran out (`on_app_limited`: the application's or the
peer's credit) drained the queue by stopping, so from version 14 neither it nor the next resumes. 128 KiB: 5/0 drops,
144 KiB: 0/0, 112 KiB 58/39 with no resume; other rows, both HyStart++-off runs and the references as on HEAD. The
16 KiB row keeps 106/128 (its cautious start is late, not resumed). Version 13 runs unchanged; the case and the
controller test (dried this round, dried the round before, not dried) hold both versions.

**Evidence:** release crd-net-tests 1,306 passed, 8 skipped; debug `[congestion]`, `[quic-connection]`, `[net-path]`
454 passed; CTest guards 19 of 19; interop against ngtcp2, picoquic and msquic and the board check 4 of 4; libFuzzer
150 s each from the corpora (congestion 263,464 runs, quic-connection 7,353), clean; LLVM 22 tidy clean.

## Next

1. CI: 47602339862 to its end, then the first run holding d60334c5 (MSVC, ARM64, clang-cl, ASan, TSan, tidy).
2. Dated Remaining: the 16 KiB row's cautious start at 1.56 against 1.01 (next a sender-side view, RFC 9002 7.8's
   half-window rule, against a receiver led by its own read clock); an application-limited sender on a jittery path
   keeps version 13's rate at version 14 in the same run (a new fixture). Carried: the credit-held note's Next 3.
3. ACK_FREQUENCY default: Prague's creep, BBR's window asking, the `ack_every` arm, a board round, the CPU clause.
4. Rotation (due next): the startup chain ([version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3);
   then BBR (one in three), the Windows and macOS waits, the coarse share.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
