# 2026-12-06: NET-PATH, a credit wait no longer resumes HyStart++'s slow start (congestion interface version 14)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[cadence note](2026-12-06-net-path-receive-window-cadence.md)'s Next 2). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug, linux-clang-fuzz;
no cloud machine. **CI:** nothing to fix: 47602339862 has no failed job (11 still running); 47610860759 was cancelled.

**Sweep of first windows on HEAD** (the deep-buffer case, HyStart++ on, CUBIC and NewReno alike): the cautious-start
check (within 4% of the reference's window over flight, 1.009) first passes at 224 KiB (190,144 of 183,972, 1.034);
240 KiB starts at 1.006. 160 to 208 KiB still miss it (1.13 to 1.40) yet drop only 0 to 12, the reference 2 to 4.
The 112, 128 and 144 KiB rows resumed slow start from the cautious phase 1, 1 and 2 times and dropped 40/59, 63/83
and 212/295 (NewReno/CUBIC), 144 KiB worse than the 16 KiB row's 106/128.

**Gates fixed before each arm ran** (`build/track-c-rw-gates.txt`): the 4% check; HyStart++-on drops within 8 of the
reference; HyStart++-off drops at most HEAD's 230/318; no sweep row above HEAD's drops; updates at most 4 x HEAD's 17;
the reference unchanged; peak at most 4 MiB.

**Arm 1, held: a read-paced early update** (`build/track-c-read-paced-early-update.diff`): an update owed each eighth
read while the peer's credit held (`limit - received`) is under two round trips at the pace the latest update measured,
the doubling judged by bytes over time. It rarely fires (16 to 19 updates against 17): right after a doubling the
credit is ample in bytes, and the hold sits in the update's travel time. 1.56 unchanged; HyStart++ off 333/232
against 318/230; CUBIC's peak 4 MiB. Missed, held.

**Arm 2, landed: version 14.** RFC 9406 section 4.3 resumes slow start when a cautious round's least RTT falls under the
baseline. A round in which the data ran out (the application's or the peer's credit, `on_app_limited`) drained the
queue by stopping, so from version 14 it (or the round after it) resumes nothing. 128 KiB: 5/0 drops, 144 KiB: 0/0,
no resume; 112 KiB no longer resumes (58/39 against 59/40); every other sweep row and both HyStart++-off runs
read as on HEAD (318/230); references unchanged. Version
13 runs unchanged; the test holds both (`test_quic_congestion.cpp`, deep-buffer case: version 13 resumes at least once
and drops more than reference + 8, version 14 resumes never and drops at most reference + 8).

**Evidence:** release crd-net-tests 1,306 passed, 8 skipped, 44,844,886 assertions; debug `[congestion]`,
`[quic-connection]`, `[net-path]` 454 passed, 8 skipped; fuzz replay of the quic-connection and congestion corpora
clean; CTest guards and the repository validators pass.

## Next

1. CI: 47602339862 to its end, then the first run holding this commit (MSVC, ARM64, clang-cl, ASan, TSan, tidy).
2. The cautious-start check (1.56 against 1.01) stays a Remaining item: the hold is in an update's travel time, not
   its size or cadence in bytes; next a sender-side view (RFC 9002 7.8: the window grows while the flight is half of it)
   against a receiver that leads by its own read clock. Carried: every item of the credit-held note's Next 3,
   `kFlights` past 12 BDPs included.
3. ACK_FREQUENCY default: Prague's creep, BBR's larger window asking, the grid's `ack_every` arm, a board round, the CPU
   clause at msquic's ACK rate.
4. Rotation (due next): the startup chain ([version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3);
   then BBR (one in three), the Windows and macOS waits, the coarse share.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
