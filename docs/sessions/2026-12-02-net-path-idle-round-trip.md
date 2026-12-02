# 2026-12-02: NET-PATH, a round trip's idle starts a new flight

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path).
Design: [pacing](../design/network-foundation.md#congestion-control-and-pacing). All runs on this PC (WSL2
linux-gcc-debug and -release, linux-clang-fuzz, linux-gcc-public-checks); no cloud machine.
**CI first:** nothing to fix: 46929886502 (d9860bd1) has no failed job (eight jobs still running), 46935116010
(b07314c9) pending; no run contains f367837b yet.

## Counts first

A temporary counter in `QuicPathControl` (not committed) recorded, at each flight from nothing in flight, the idle
since the last acknowledgement (under a smoothed RTT, up to a send quantum, past it) and whether a reset there lifts
the bound, and at each bound that binds the host turn against the minimum RTT. On the board's fixed 64 KiB run
(`quic_board.py --workload bytes --window 65536 --fixed-windows`, one round), each 1 GiB sender's flights started
2,136 and 864 times within a round trip of an acknowledgement, 3 and 2 times between a round trip and a quantum
(lifting the bound twice in each), never after a quantum: a round trip's idle lifts it twice a GiB there. The `fits` row (1 ms turns): none.
The 50 us row's second write (400 us idle): once, and it lifts the bound.

## Fix

A flight after idle is new to the flight-burst bound when nothing was acknowledged for a smoothed RTT or a send
quantum, the shorter (was the quantum alone).

## Evidence

- Executor-turn case, its second write now after 8 idle turns (400 us at 50 us, so under a quantum; the case checks
  both sides): 50 us over 40 us, 10 Gbit/s: 1,198 MB/s, 18 drops (HEAD 285: fails the 90% check); 500 us over
  100 us: 119.8 MB/s, 16 drops (HEAD's). `fits` 105.3 MB/s, no drop, HEAD's exactly.
- Board, `--workload bytes`, MiB per CPU-second and per wall second, 5 interleaved rounds. One binary with a
  temporary switch for the rule (two builds of one source differ by layout): fixed 64 KiB windows, round trip's
  rule 403/652 against the quantum's 405/647, arms swapped 415/669 against 408/654. Against 720d37d5's build: fixed
  397/631 against 409/660, swapped 390/619 against 407/647 (the layout floor, which the one-binary pair removes);
  tuned windows 626/1,167 against 612/1,145.
- crd-net-tests (linux-gcc-debug): 1,241 cases, 1,233 pass and 8 skip, 2,104,317,622 assertions. libFuzzer
  (`fuzz.py run`, linux-clang-fuzz): net-congestion 143 s, 312,739 runs; net-quic-connection two jobs 210 s,
  26,411 runs; no artifact. linux-gcc-public-checks: the 38 `crd-check`, `crd-no-` and `crd-net` CTests pass,
  interop rows among them. LLVM 22 tidy clean on the three changed sources; clang-format changes no added line.

## Not separated

The fixed 64 KiB window polled every 500 us over 100 us stays at 27.0 MB/s under the bound (39.9 at the
controller's burst). Its flights run dry on credit, as the board's do, so no idle rule reaches it, and the counts
give no clean separator: the turn outlasts the bound's pacing interval on every bind of both, and the turn is 4.5
minimum RTTs there against 0.6 and 1.75 on the board's two arms. Not tried further (no-grind rule).

## Next

1. The slow-start window held to the flight the burst leaves (the 60 Hz reductions and drops).
2. Waits finer than a millisecond for the Windows stream host (WSAPoll) and macOS.
