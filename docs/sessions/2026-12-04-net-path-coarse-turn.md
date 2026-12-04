# 2026-12-04: NET-PATH, a host's turn is coarse by its bytes, not its millisecond (congestion interface version 11)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the dry-swap note](2026-12-04-net-path-dry-swap.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here.
**CI:** nothing to fix. 47305814979 (0ab8434b) runs with no failed job; 47322146146 (3534f41f) was cancelled;
47329218244 (e749377c) is pending.

## Cause

A 1 ms host 5% early or late measures its shortest turn, 952 to 997 us: under the send quantum, so version 10 held it
to one train a turn (64,768 bytes), 62.4 MB/s of 1 Gbit/s at 2 ms with the 774 KB or the 1 MiB window, where an exact
millisecond moved 105.3 and 119.7. A 750 us host moved 83.5 the same way, and a 250 us host at 10 Gbit/s 20%.

## What landed

- `congestion_turn_coarse`: from version 11 a turn is coarse wherever its whole datagrams at the pacing rate pass one
  train; before it, from a send quantum. The window controllers' turn burst and the path's half-RTT bound read it.
- The controller alone was not enough: a 500 us host over 100 us then kept a recovery's dry flight of two 41 KB
  bursts as the path's bound for good, 82.6 MB/s, until the path read the turn as the controller does (123.1).
- Tests: the predicate's edges (versions 10 and 11, whole datagrams, 64-bit overflow, 1472-byte trains); jittered 1 ms
  rows for NewReno and CUBIC with both windows and a version 10 arm; 500 us (also jittered) and 750 us polled rows with
  a version 10 arm; the 64 KiB held row (version 10 keeps the bound, 27.0 MB/s; 11 lifts it, 32.8) and a 200 us host
  with 32 KiB that keeps it under 11 (14,720 against 24,000 bytes a burst); the 250 us host
  at 10 Gbit/s (version 10 20.5%, 11 96%, 3,012 drops and 14 reductions through 2 MiB). The fuzz oracle reads v11.

## Evidence (WSL2: linux-gcc-release, -debug, -public-checks, linux-clang-fuzz)

- Jittered 1 ms: 100.6 (774 KB, 0 drops) and 118.8 MB/s (1 MiB, 53 drops against the exact host's 128).
- Polled over 100 us, 1 MiB, version 10 against 11: 500 us 120.4 MB/s, 32 drops against 123.1, 309; 750 us 83.5, 0
  against 120.0, 544 (first slow start; the second write loses none); a 50 us host there 120.2, 344 (Next 1).
- Grid (400 rows, version 10 tree against 11): 2 rows differ, 1 Gbit/s, 100 us, 250 us turns, 512 KiB: same share,
  drops 600 to 625 (NewReno) and 882 to 899 (CUBIC).
- Loopback board, 5 rounds interleaved against e749377c: 64 KiB fixed 447 against 450 MiB per CPU-second (the bound
  holds); 1 MiB fixed 681 against 677, wall 1,275 against 1,203; tuned 699 against 691; bursts within noise.
- Debug: 1,287 cases (1,279 pass, 8 skipped) and 20 guards pass. `picoquic_interop.py` 50 of 50.
- Fuzz: `corpus-congestion` replays clean; seed 2 1,028,286 runs (600 s) clean; `crd-fuzz-net-quic-connection`
  11,531 runs (300 s, seed 3) clean. Seed 5 failed the dry-flow oracle (NewReno, unpaced; input
  `crash-1a0abffc...`), equally on e749377c's engine: a Retry's reset, not version 11 (below).

## The seed-5 dry-flow red (fixed)

- Cause (traced): NewReno, unpaced. A send past the window set the round's hold; a Retry reset the window to 44,160
  but kept the rounds, holds and dry phase, so a 3 KB flight's first acknowledgement grew it to 45,668.
- Fix: `WindowController::restart` (construction and a Retry) clears the rounds, holds, dry phase, restart flags,
  last acknowledgement and the host turn's pacer hold (the first packet after it restarts its pacing). A case per
  window controller; without the clear 15 checks fail, without the pacer hold's 2. The input joins the corpus.
- Debug: 1,288 cases (1,280 pass, 8 skipped) and 20 guards. Fuzz: the corpus replays clean; seed 5 1,055,164 runs
  (600 s), seed 7 570,554 and seed 11 534,178 (300 s each) clean; `crd-fuzz-net-quic-connection` 12,443 runs (300 s,
  seed 4) clean; release `[congestion],[net-path]` and `picoquic_interop.py` 50 of 50 pass again.

## Next

1. The 750 us host's first slow start drops 544 against the 50 us host's 344 (version 10: none at 66%): cut it.
2. Prague on a jittered 1 ms host (967 us: its train cap still reads a quantum, 77.2 MB/s with a 1 MiB window).
3. NewReno's and CUBIC's 105.3 MB/s on the fixed 774 KB window (Prague 111.0): count the turns at the burst floor.
4. Carried: the lossless gap (103 against 112 MiB/s) and its window cuts; the slow-start window under a pacing-limited
   flight with data waiting; the dry reading, the two-trains change (now version 12) and the drain trace; CI reads.
