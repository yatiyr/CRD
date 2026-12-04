# 2026-12-04: NET-PATH, a case for each untested branch of the pacer-hold rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the paced-credit note](2026-12-04-net-path-paced-credit.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 on this
PC. **CI:** nothing to fix. 47265327955's win-debug, win-asan and clang-cl jobs and 47262679732's asan shard 1
(attempt 2) were still running; no later push run has started.

## What landed

- `test_quic_congestion.cpp`: a datagram backlog on 1 ms turns (a queue of 256 full datagrams refilled each turn,
  1 Gbit/s, 2 ms, a one-BDP drop-tail queue) must move at least 95% of what a stream kept full moves, for NewReno,
  CUBIC and Prague. The congestion Pair takes DATAGRAM limits.
- `test_quic_connection.cpp`: a stream pinned to path ID 1, which yields its data to the idle, faster path ID 0, with
  a fixed 128 KiB window on 1 ms turns, ends at its halfway window and within three times its flight, path ID 0
  carrying none of it.

## Evidence (WSL2 linux-gcc-debug, this PC)

| Case | HEAD | Branch removed |
|---|---|---|
| Datagrams against stream, Prague (MB/s) | 73.7 against 68.6, pass | 58.7 against 68.6, fails |
| Datagrams against stream, NewReno / CUBIC | 112.3 / 120.9 against 113.9 / 119.6 | unchanged |
| Pinned credit stream, yielding path | 222 KB over 106 KB, pass | 350 KB over 106 KB, fails |

- Prague is the controller the pacer holds under half its window here: its send quantum learns no host turn
  (`train_cap` and `host_turn_ns` are NewReno's and CUBIC's alone), so its stream fills 55% of the link where NewReno
  and CUBIC fill 91% and 96%. That is a new Remaining item on the row.
- The yielding path's case needs path ID 1's round trip at 2 ms: at 4 ms, or with a 64 KiB window, each credit burst
  leaves within a turn and the call changes nothing.
- No case catches the third variant tried, any queued datagram counting as enough. Datagrams go first in a turn, so few
  wait at a hold. With 12 a turn beside a 128 KiB credit flight the window ends at 351 against 431 KB, both inside the
  credit rows' bound of three times the flight. The rows tried (2, 6, 12 and 24 a turn) were not kept.
- Debug: 1,283 cases (1,275 pass, 8 skipped), the 11 `[.netns]` cases and the 19 guards pass. clang-format 20.1.8
  on the added lines: clean. No engine code changed, so interop and fuzz were not rerun.

## Next

1. Prague on coarse host turns: teach its send quantum the host's turn as NewReno and CUBIC learn it, or show why
   L4S pacing must not.
2. Carried: the lossless gap (103 against 112 MiB/s) and the receiver's window cuts on that link; the slow-start window
   under a pacing-limited flight with data waiting; the dry reading, version 10 and the drain trace; CI reads.
