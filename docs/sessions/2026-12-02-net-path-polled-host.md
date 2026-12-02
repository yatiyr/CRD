# 2026-12-02: NET-PATH, a host polled finer than a millisecond fills its link

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path).
Design: [pacing](../design/network-foundation.md#congestion-control-and-pacing). All runs on this PC (WSL2
linux-gcc-debug, -release and linux-clang-fuzz; LLVM 22 tidy on the win-debug database); no cloud machine.
**CI first:** nothing to fix: 46882016687 (f324cb42) has no failed job (four Windows jobs running); the later runs
were cancelled by newer pushes.

## Cause and fix

The follow-up asked for a deterministic arm of the send-quantum clause. Driving it found the clause's cost: a host
polled once a turn finer than a millisecond, whose turn is half the minimum RTT or more, locks exactly as the 60 Hz
host did (each round two bursts, the bound frozen at half a handshake's flight). `QuicPathControl` now notes whether
the window or the pacer held the path (`on_limited`, storage aside) before the flight that ran dry; a sub-quantum turn
of half the minimum RTT keeps the controller's burst until such a held flight runs dry, then the bound as before.

## Evidence

- 32 MiB, 512 KiB queue, 1 MiB windows: a turn every 500 us over 50 us each way, 1 Gbit/s: 120.4 MB/s, 2 reductions,
  31 drops (HEAD 28.6, 0, 0); every 50 us over 20 us, 10 Gbit/s: 1,205 MB/s, 3 reductions, 33 drops (HEAD 314).
  Every 20 us over 10 us: 1,204 on both. The fixed 64 KiB rows are HEAD's exactly (20, 50, 250, 500 us turns).
- The clause holds the board: without it, `quic_board.py --workload bytes --window 65536 --fixed-windows`, 5
  interleaved rounds against d9860bd1's board, read 505 against 693 MiB per wall second and 389 against 421 per
  CPU-second, client waits 31 against 17 a MiB. With the fix: 667 against 672 wall, 412 against 417 CPU, waits 17
  against 16; tuned windows (default board): 1,114 against 1,095 wall, 626 against 622 CPU.
- New arms in the executor-turn case: both 1 MiB rows above at 90% of the link (8 reductions, 1,000 drops at most),
  their measured turn exact and twice it at least the minimum RTT; the 64 KiB row's path burst stays under the
  controller's. Teeth: HEAD's engine fails the 1 MiB arms; the engine without the quantum clause fails the 64 KiB arm.
- crd-net-tests (linux-gcc-debug): 1,241 cases, 1,233 pass and 8 skip, 2,070,703,590 assertions. libFuzzer
  (`fuzz.py run`, linux-clang-fuzz): net-quic-connection two jobs 286 s, 32,352 runs; net-congestion 173 s,
  362,863 runs; no artifact.
- linux-gcc-public-checks: the 38 `crd-check`, `crd-no-` and `crd-net` CTests pass, interop rows among them.
- LLVM 22 tidy clean on the three changed sources; clang-format changes no added line.

## Next

1. The fix covers a connection's first write only: a second 16 MiB write after 8 idle turns (500 us, 1 MiB windows)
   meets the bound from the first write's dry tail, 28.5 MB/s, as does the 64 KiB polled host (27.0, 39.9 at the
   controller's burst). Find what separates a host whose turn spaces its sends from one woken by its peer's
   datagrams, keeping the board's fixed windows.
2. The slow-start window held to the flight the burst leaves (the 60 Hz reductions and drops), then BBR's turn.
