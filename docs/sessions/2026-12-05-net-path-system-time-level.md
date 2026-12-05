# 2026-12-05: NET-PATH, the client's system time is level with msquic's, and a canary PING keeps to the window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 release, debug and clang-fuzz; no cloud machine.
**CI:** nothing to fix: 47514834890 (3d497002) passed; 47526852816 has no failed job; 47540686929 was cancelled.

**Client system time: level.** The 2026-12-04 reading (0.25 against 0.14 s a GiB) was each whole client under perf at
4 GiB. As the board measures (ru_stime's slope, 64 MiB to 1 GiB, interleaved), nine rounds at 1 MiB windows read
medians of 0.138 against msquic's 0.152 s a GiB, crd-net lower in six; three earlier sets 0.146, 0.160 and 0.148
(64 KiB) against 0.160, 0.143 and 0.143. Both ends lead or match msquic in every set (823 / 742 MiB per CPU-second at
best). A scratch `LD_PRELOAD` shim read the client's send calls at 622 against 537 TSC cycles a datagram in one run.

**Board** (`--workload bytes`, five rounds): the bulk table now gives each end's system time per MiB (22 unit tests,
`--check --cross` pass). 1 MiB: 856 against 799 MiB per CPU-second, then 833 against 796 (system 106 and 121 us a MiB
against 87 and 106); 64 KiB: 800 against 802. Server sleeps a MiB: 4.0 and 4.2 against 4.0 and 4.6 at 1 MiB; 3.5
against 2.7 at 64 KiB, the client 1,452 against 1,483 there: open.

**Canary PING (fixed).** `put_owed_ping` gave a due canary's PING to ACK-only packets with no room check: in release
`[net]`, 10 with the flight already over the window (up to 18.5 KB, after reductions), against RFC 9002 section 7. It
now waits for the floor's room, as a data canary does (`gate_data` takes the floor-limited size). The fixture's `Filter`
gains `took()` after receives and timers; `OverWindow` counts a send that raised its end's flight past the window. The
hostile datagram case has the teeth (8 failures under the old rule, none now); the PMTU fall cases' checks pass under
both. Release `[net]` 1,079 pass; the 400-seed datagram sweep passes; debug connection, PMTU, datagram and `[net-path]`
cases pass; 19 guards; fuzz replay clean, 12,739 runs in 300 s; LLVM 22 tidy clean on the three sources.

**Dry cut, on paper.** A floor-size packet after the grant would find the fall at 1484.045 ms (span 44.7 ms), but it
is a second send past the window. The dry cut stays held.

## Next

1. CI: 47526852816, then 47544195040 (e09998dc, the first holding 1f488206 through this batch). Bulk batch two: 64 KiB
   server sleeps; the 622-cycle send (more runs); netem split link (103 against 112 MiB/s) and its window cuts; the
   discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); drain-excuse Next 4; the 4-turn ramp;
   single-datagram loss; the served 60 Hz RTT; the asking row; the held writer. Startup chain: in-phase pair under P,
   jittered 1 ms estimator, send-gap turn, guarded P, unit draft to version 13, RFC 9002 7.8 with 2196 `Flow`, 500 us
   jittered row, 60 Hz short cap, 750 us 119.33. ACK_FREQUENCY default: CUBIC's LEO data, Prague trajectory 0, explicit
   off, `ack_every`, `--ack-frequency` round, CPU clause. Then share remedies, BBR (one in three), Windows and macOS waits.
