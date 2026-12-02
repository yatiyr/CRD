# 2026-12-02: NET-PATH, the pacer's release quantum from the proven train

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows
[the BBR control and release quantum](2026-12-02-net-path-bbr-control-and-release-quantum.md); still unpushed with it.
Runs on this PC (WSL2 linux-gcc-release, -debug, -public-checks and linux-clang-fuzz). **CI first:** nothing new.

**Correction:** the last note's half-burst board figures (130 against 28 MiB per CPU-second, 157-158, 37.7 datagrams
a message) came from unoptimised builds against a release control: void. In release builds HEAD reads 76 against
134 (100 Mbit/s, 20 ms) and 278 against 353 (1 Gbit/s, 2 ms): the single-datagram release is the finer waits' cost.

## The rule (congestion interface version 9)

- `CongestionController::release_quantum(rtt)`: for NewReno and CUBIC the train length past the initial window the
  path's losses have proven, at most a millisecond of the pacing rate (a cap proven fast holds no slow sender long);
  0 for BBR, Prague, SCReAM and GCC. After a send that ran the credit out, `Pacer::release_ns` waits for it, at most
  half the burst. A quantum of 0 is version 8 exactly.
- The half-burst rule broke shallow exact-timer rows: a burst is floored at the initial window (above a 12 KB queue)
  and BBR's is an untaught rate quantum. An exact-timer host's datagrams prove no train past the initial window (train
  cap 12,000 for 5 s on every probed row), so its quantum stays 0; the board's real host proves 24,000 and 64,768.

## Evidence

- Simulator grid, version 8 against 9, 144 rows (NewReno, CUBIC, BBR, Prague; 100 Mbit/s, 1 Gbit/s; 1, 20 ms; 12 KB,
  64 KiB, BDP queues; exact, 250 us, 1 ms turns; 5 s): all identical in link share and drops, before and after the
  rate bound.
- Board against a86eb8e1 (before the finer waits), `--sent-packets 8192`, interleaved rounds (MiB per CPU-second),
  the committed code: 100 Mbit/s 20 ms 137 against 137 (7.0 datagrams a message against 6.9), 1 Gbit/s 2 ms 361
  against 354 (wall 114 against 110 MiB/s); before the rate bound 136 and 133 against 134 and 144, 371 and 371
  against 356 and 342, client waits 118-125 against 98-103 a MiB (the residual). With a 100-packet netem queue at
  100 Mbit/s: 118 and 114 against 117 and 122, wall 10 against 11 MiB/s twice (open), where HEAD read 57 (wall 8).
- Tests: the pacer's quantum (instant, half-burst cap, trains, late wakes), the controllers' (0 fresh, at version 8,
  after reset, for BBR and Prague; proven past the initial window; a millisecond of a slow rate; 0 on an exact timer
  and positive at 1 ms turns over 1 Gbit/s and 20 ms, though 1 ms turns at 100 Mbit/s prove none), the fuzz invariant.
- linux-gcc-debug crd-net-tests 1,211 of 1,220 pass, 8 skip (the case above then moved to 1 Gbit/s); after the rate
  bound `[congestion],[net-path]` 328 of 336 pass, 8 skip, the congestion corpus and 19 guards pass, libFuzzer
  `crd-fuzz-net-congestion` 679,764 and 481,954 runs (360 and 240 s) clean, LLVM 22 tidy clean.
- "cerid bbr" interop rows, one run: 18 of 20. Both failures are BBR's own, which version 9 leaves as it was (BBR's
  quantum is 0): Cerid's BBR client queued 31.8 ms toward the server; Cerid's BBR echo server dropped 35.

## Next

1. The push waits for the 180 interop rows twice; the BBR Startup overshoot first (`extra_acked` bounded by the
   return path's measured queue).
2. BBR has no release quantum and the board runs CUBIC only; BBR's comes with its loss-taught train cap.
