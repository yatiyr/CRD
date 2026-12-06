# 2026-12-06: NET-PATH, ACK_FREQUENCY by default: a dark path's tie with a live tail loss, and the PMTU silences

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (the
[ACK default note](2026-12-05-net-path-ack-default-outages.md)'s Next 4). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 only; no cloud machine. **CI:** nothing to fix:
47583801356 passed; 47602339862 (the first run holding 35bbe059) runs with no failed job.

**Dark path's probe bytes** (traced with prints, removed; `build/track-c-dark-tie-trace.diff`). Asking, the client
sending: the live path's last two datagrams overflowed the shared bottleneck, its probe timeout fired first
(3,287.6 ms) and the dark path's (3,314.1 ms) found one timeout each. `held_dark()` ranked by count alone, so the dark
path's two probes went as 1,200-byte packets of data (2,622 bytes against 1,152). **Fix:** `QuicRecovery::carried_ns()`
(when the newest acknowledged ack-eliciting packet of the path's 4-tuple left) breaks a tie at the slot's own count
in `fresher_path()` (3,174.5 against 3,126.5 ms there); every other state ranks as before. The dark case gains four
asking runs on the same seeds and checks the tie was taken; teeth: HEAD's rule fails it (2,622). Recovery unit checks
cover ACK-only, older, old-path, off-path and new-path acknowledgements (teeth: counting other paths' packets fails).

**PMTU silences.** Asking, the probe timeout is 51 ms against 66 (srtt 40 ms; the delay asked is 10 ms against 25, read
from the two), under two of the case's 30 ms sends, so after a canary the silence asks again where a suspicion
does unasked (3 silences, found at 339 ms, against 1 at 369). The case runs both arms: unasked keeps exactly 1 (0 where
the server probed); both check the documented rule, each silence answered by a canary before the next and the
closest two more than a probe timeout apart. HEAD asking: datagrams 3 (closest 90 ms), streams 1 or 0. Teeth: a canary
that does not restart the clock puts two 30 ms apart (10 failures).

**Recount, the struct's default on:** crd-net release 1,306 of 1,314, 8 skip, none fail. The congestion and connection
fixtures set the flag per arm (Prague's step and the frequency case among them), so the default reaches only cases
that leave it; Prague's asking arm is still untraced. The default stays off.

**Evidence (final tree):** release and debug crd-net (1,314 and the 195 multipath, PMTU and recovery cases), the 11
netns cases, 19 guard CTests, ngtcp2, picoquic and msquic interop and the board check, corpus replays clean;
libFuzzer 386,679 recovery and 12,452 connection runs clean before the tie gate (seed 61); LLVM 22 tidy clean.

## Next

1. CI: 47602339862 to its end (MSVC slot size, ARM64, clang-cl, ASan, TSan, tidy), then this push's run.
2. Bulk gap (its two batches): every item of the [credit-held note](2026-12-06-net-path-credit-held-slow-start.md)'s
   Next 3, `kFlights` past 12 BDPs included.
3. ACK_FREQUENCY default: Prague's creep per cycle and whether it moves with the client packets' bytes; BBR's larger
   window asking; the grid's `ack_every` arm; a `--ack-frequency` board round; the CPU clause at msquic's ACK rate.
4. Rotation (next: the startup chain, every item of the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s
   Next 3); then BBR (one in three), the Windows and macOS waits, the coarse share.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
