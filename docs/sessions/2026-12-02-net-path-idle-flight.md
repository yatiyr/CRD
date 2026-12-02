# 2026-12-02: NET-PATH, a flight after idle is a new one to the flight-burst bound

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path).
Design: [pacing](../design/network-foundation.md#congestion-control-and-pacing). All runs on this PC (WSL2
linux-gcc-debug and -release, linux-clang-fuzz, linux-gcc-public-checks); no cloud machine.
**CI first:** nothing to fix: 46929886502 (d9860bd1) has no failed job (still running), 46935116010 (b07314c9) pending.

## Cause and fix

The previous note's first item: a second 16 MiB write after 8 idle turns (500 us turns, 100 us path, 1 MiB windows)
held each turn to the initial window, 14,720 bytes against the controller's 64,768, with two bursts in flight. The
first write's tail had run dry after the window and the pacer held it, so the bound applied, from a flight that
drained to nothing. `QuicPathControl` now starts a flight after an idle of a send quantum (nothing in flight, no
packet acknowledged for a quantum: the window controllers' cold flight, same constant) as a new one: what held the
flight before says nothing of its data, as a handshake's says nothing of the first data's.

## Evidence

- Second write (new arm of the executor-turn case, idle 8 turns and a quantum at least): 500 us over 100 us,
  1 Gbit/s: 119.8 MB/s, 16 drops (HEAD 28.5); 50 us over 40 us, 10 Gbit/s: 1,198 MB/s, 18 drops (HEAD 285). Teeth:
  HEAD's engine fails both 90% checks. The `fits` row is HEAD's exactly (105.3 MB/s, no drop), the 64 KiB polled row
  too (27.0 MB/s).
- Board, `--workload bytes`, 5 interleaved rounds against b07314c9's board, MiB per CPU-second and per wall second:
  fixed 64 KiB windows 415/647 against 421/651, swapped arms 364/565 (fix) against 353/543 (HEAD); tuned windows
  617/1,028 against 626/1,095. An A/A run (HEAD in both arms) read 620/1,051 against 630/1,134: the tuned wall gap is
  the arm position, not the change.
- Rejected, on deterministic evidence: recording the dry flight once per dry episode (the first report, not the
  drained ones) put 21 drops in the `fits` row (1 ms turns, a window the path holds) and took it from 105.3 to
  100.2 MB/s. Set aside, not disproven: idle after a smoothed RTT (fixes the 50 us row's 400 us idle too) read
  412/664 and 407/640 against 422/688 and 421/691 on fixed windows; an empty flight's report resetting the hold was
  level on fixed windows and untested on the 50 us row.
- crd-net-tests (linux-gcc-debug): 1,241 cases, 1,233 pass and 8 skip, 2,104,317,491 assertions. libFuzzer
  (`fuzz.py run`, linux-clang-fuzz): net-quic-connection two jobs 227 s, 27,792 runs; net-congestion 144 s,
  282,656 runs; no artifact. linux-gcc-public-checks: the 38 `crd-check`, `crd-no-` and `crd-net` CTests pass,
  interop rows among them. LLVM 22 tidy clean on the three changed sources; clang-format changes no added line.

## Next

1. The 50 us host after an idle shorter than a quantum (400 us: 285 MB/s of 10 Gbit/s) and the fixed 64 KiB polled
   row (27.0 against 39.9): count the idle resets each rule fires on the board's fixed-window run (a temporary
   counter), deterministically, before any more wall rounds.
2. The slow-start window held to the flight the burst leaves (the 60 Hz reductions and drops), then BBR's turn.
