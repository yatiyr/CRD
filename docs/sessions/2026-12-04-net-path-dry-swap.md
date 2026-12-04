# 2026-12-04: NET-PATH, a live swap keeps the window's holds and the dry phase

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the Prague host-turn note](2026-12-04-net-path-prague-host-turn.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here.
**CI:** nothing to fix. 47265327955 and 47262679732 (attempt 2) passed every job; 47305814979 (0ab8434b) runs, no
failure yet; 47322146146 (3534f41f) pending.

## Cause of the dry-flow red

Traced from the kept input (CUBIC, 6,128-byte datagrams, dry bit): its flight ran dry under half a 75,501-byte window
(the hold of op 7), then a live swap to NewReno. The swap carried the window and `limited` but not the non-validated
phase, and seeded the hold as the new controller's own round: its acknowledgements grew the window at once and for
two rounds more, to 149,029 (bound 147,072: four times the 24,512-byte peak flight and eight datagrams). The engine
of 0ab8434b failed the same way; the swap, not version 10, was at fault.

## What landed

- `CongestionState` gains `stored` (the storage held this round or the round before) and `dry` (RFC 7661's phase).
- `WindowController::seed` carries the window's or pacer's hold, the storage's hold and the phase as the round before
  the new controller's first. That round ends a round trip after its first send, so each hold reaches one round past
  its own and the phase ends with it unless the data runs out again, as without a swap. A storage hold was dropped by
  every swap before (the window grew in rounds the storage held); a pacer hold reached two rounds on, not one.
- Tests: the dry case gains a swap block (CUBIC to NewReno, NewReno to Prague, Prague to CUBIC); a new case proves a
  hold reaches one round past a swap and a storage hold blocks growth through it, into each window controller; BBR
  reports neither. The fuzz harness checks `stored` and `dry` against the coupled twin, a swap's carried holds and
  phase, and none from BBR, SCReAM or GCC. The input joins `corpus-congestion` (`f8244075...`).

## Evidence (WSL2, linux-gcc-debug and linux-clang-fuzz)

- Debug: 1,286 cases (1,278 pass, 8 skipped) and the 20 guards (`crd-check|crd-no-|fuzz-net-congestion`) pass.
- Teeth (the two cases): the hold seeded as the new round's own fails 6 checks, the storage hold dropped 6, the
  phase dropped 9; restored, 120 assertions pass.
- Fuzz: the corpus (with the input) replays clean. Seed 2 ran 1,042,066 runs in 600 s clean (the red came after about
  720,000); with the dry phase alone carried it ran 1,079,846 clean. Seed 5 ran 534,259 runs in 300 s
  clean.

## Next

1. NewReno's and CUBIC's 105.3 MB/s on the fixed-window row (Prague 111.0) and the jittered 1 ms host (967 us).
2. Carried: the lossless gap (103 against 112 MiB/s) and its window cuts; the slow-start window under a pacing-limited
   flight with data waiting; the dry reading, the two-trains change (now version 11) and the drain trace; CI reads
   (47305814979, 47322146146 or the first finished run containing c28529fa: MSVC, ARM64, tidy, sanitizers).
