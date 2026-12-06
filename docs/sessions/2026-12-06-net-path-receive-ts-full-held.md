# 2026-12-06: NET-PATH, every acknowledged packet stamped: arm D's exact-row cost goes, the jittered rows still miss

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the
[macOS waits note](2026-12-06-net-path-macos-fine-waits.md). User decision (2026-11-01): "I WANT NET DONE PROPERLY AND
GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine.
**No engine code landed; version 13's regression is still live on main.**

**CI.** Push runs skip the macOS lane, so a complete run was dispatched on 8b9d163c (47637874725). crd-net's first
macOS build failed on six sign conversions: Apple Clang reports as `AppleClang`, so the clang-only
`-Wno-sign-conversion` does not reach it. 33110b88 fixes them in the source (the macOS check is kept); WSL clang 18 with
the warning on flags all six on HEAD and none after, and release `[net][ingress]`, `[http2]`, every
`test_quic_connection` case and the admission corpus replay pass. 47619381047 passed. Complete run 47639041061 holds it.

**Gates, fixed first:** HEAD's phase bounds (99.3, 105.1, 101.0, 89.6 MB/s); jittered drops and reductions at or under
the exact host's; exact rows at 98% of HEAD; the jittered 1 ms fits row at 118.9, 0 drops. Prediction: full stamps
return the exact 2 ms rows to 111.7 and 117.3.

**Arm:** D2, `kQuicMaxReceiveTimestamps` 256, per-ACK count from the environment. Controls in one binary: arm B
unstamped gave HEAD's 12 rows and D2 at 32 the last note's, byte for byte; no untimed head on any row (297 to 466).

- **Prediction met:** exact 2 ms rows 111.7 and 117.3 (st0), against 104.6 and 106.1 at 32. Sparse heads were D's cost.
- **Unstamped (st0) jittered rows:** 81.1, 84.0, 86.3, 90.3 MB/s, 0 drops. Three bounds missed. The lessons teach
  70,656 to 85,376 bytes a turn on the 2 ms fits row: the peer stamps at its own turn, so its wait reads as a queue.
- **Stamped (st1):** 100.5; 99.4 (65 drops); 95.5 (5 drops); 85.9 (48 drops), and the kept 1 ms fits row falls to
  106.8. The 2 ms fits row's lessons step 148,672 to 114,816, under the link's 125,000 a turn.

**What it shows:** heads timed at both ends' arrivals still teach a drain under the link on the jittered host, and
arrival stamps without the extension miss too (the [arrival-stamps note](2026-12-06-net-path-arrival-stamps-held.md):
87.7, 87.8, 90.4, 80.2), so the receive-timestamp line closes. Left: the lesson counts turns that idled even when every
head is timed, and a peer without the extension still needs a bound on its turn wait (untested).
Held: `build/track-c-receive-ts-full-held.diff` (arms B, C, D, D2, G, T, the per-ACK variable, the lesson trace).

## Next

1. CI: 47639041061's macOS lane (crd-net's link and first tests on Apple Clang; any macOS syntax check runs with
   `-Wsign-conversion` on): fix every red, read the fine-wait times. Then 47635552720 (61c45b5a onward).
2. The regression (first priority): hold the st1 lesson (114,816) against the bottleneck's own bytes in each counted
   turn to name the idle turns; then the turn-wait bound for a peer without the extension.
3. Rotation (one in three; the startup chain's turn): the 750/500 us hosts' first slow start, arm D on arrival times.
4. macOS, once green: the stream host's ready set on kqueue, an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
