# 2026-12-06: NET-PATH, every acknowledged packet stamped: arm D's exact-row cost goes, the jittered rows still miss

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the [macOS waits note](2026-12-06-net-path-macos-fine-waits.md).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **No engine code landed; version 13's regression is still live on main.**

**CI.** Push runs skip the macOS lane, so a complete run was dispatched on 8b9d163c (47637874725). crd-net's first
macOS build failed on six sign conversions: Apple Clang reports as `AppleClang`, so the clang-only
`-Wno-sign-conversion` does not reach it. 33110b88 fixes them in the source (the macOS check is kept); WSL clang 18 with
the warning on flags all six on HEAD and none after, and release `[net][ingress]`, `[http2]`, every
`test_quic_connection` case and the admission corpus replay pass. 47619381047 passed. Complete run 47639041061 holds it.

**Gates, written before any arm value:** HEAD's four phase bounds (99.3, 105.1, 101.0, 89.6 MB/s); jittered drops and
reductions at or under the exact host's; the exact rows at 98% of HEAD (108.8, 120.5, 111.7, 117.3); the jittered 1 ms
fits row kept at 118.9 with 0 drops. Prediction: full stamps return the exact 2 ms rows to 111.7 and 117.3.

**Arm.** The held arm D2 with `kQuicMaxReceiveTimestamps` 256 and the per-ACK count from the environment. Controls in
the same binary: arm B unstamped reproduced HEAD's 12 rows byte for byte, D2 at 32 the last note's D2 rows byte for
byte. Premise: no untimed head on any of the 24 rows (297 to 466 timed heads each).

- **Prediction met:** exact 2 ms rows 111.7 and 117.3 (st0), against 104.6 and 106.1 at 32. Sparse heads were D's cost.
- **Unstamped (st0) jittered rows:** 81.1, 84.0, 86.3, 90.3 MB/s, 0 drops. Three bounds missed. The lessons teach
  70,656 to 85,376 bytes a turn on the 2 ms fits row: the peer stamps at its own turn, so its wait reads as a queue.
- **Stamped (st1):** 100.5; 99.4 (65 drops); 95.5 (5 drops); 85.9 (48 drops), and the kept 1 ms fits row falls to
  106.8. The 2 ms fits row's lessons step 148,672 to 114,816, under the link's 125,000 a turn.

**What it shows:** a head timed at both ends' arrivals still teaches a drain under the link on the jittered host. Real
socket stamps (the st1 configuration) therefore cannot land the oracle on this drain either: HEAD's heads with stamps
read 76.9, 83.1, 97.1 and 77.4 (st1 of arm B). The receive-timestamp line closes here. What is left is the lesson
itself, which counts turns that idled even when every head is truly timed.

Held: `build/track-c-receive-ts-full-held.diff` (the receive-timestamp plumbing, arms B, C, D, D2, G and T, the
per-ACK count variable, the lesson and loss trace).

## Next

1. CI: 47639041061's macOS lane (crd-net's link and first test run on Apple Clang): fix every red, and read the three
   fine-wait cases' times. Then 47635552720 (MSVC, clang-cl, ARM64 and ASan for 61c45b5a onward). Fix any red first.
2. Rotation (due next): the next other NET-PATH Remaining item with no batch since 2026-12-03.
3. The regression: hold the st1 lesson (114,816) against the simulated bottleneck's own bytes served in each counted
   turn, to name which counted turns idled; the remedy follows from that count, not from another head.
4. macOS, after the lane is green: the stream host's ready set on kqueue in place of the poll set, with an entry of no
   interest woken by its hang-up.
5. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D on arrival times; the frame-host
   note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave; the random-loss note's 1%
   row (the server's train first) and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
