# 2026-12-06: NET-PATH, a coarse host's first drain reading over a span of send quanta

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[pinned-cap note](2026-12-06-net-path-sixty-hz-pinned-cap.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine.
**CI:** the macOS lane's only red (47668094613 on the kqueue set, 47651431097 on poll) was "a socket that fills is
reported writable once it drains": room opened after the first fill with the peer reading nothing (cause unconfirmed:
send autosizing or loopback draining into the peer). 1a370d031 refills until a wait reports nothing, each report
before that a write must take, for both poller cases that need a full socket.

## Rule, gates and predictions (committed before the run)

Arm E: `TurnDrain` publishes its first reading once its counted standing turns reach n = clamp(ceil(kHostTurnGaps
send quanta / turn), 2, kHostTurnGaps), their mean; it counts on, and from the kHostTurnGaps-th turn publishes as
HEAD. The queue a path holds is time, so the first reading must come within a span of time, not of turns: a host
turning every send quantum or finer counts kHostTurnGaps as HEAD (byte-identical), a 60 Hz host 2 (one turn reading
two turns' frames is offset by its neighbour's, the bunching the mean exists for).
- Rows (`build/track-c-span-reading-trace.diff` plus arm E behind `CRD_ARM`, one binary): 60 Hz exact and jittered
  served (`CRD_ROW_SPEC` 16666667,12500000,1048576,1000000,{0,0 | 1,5},0) under HEAD, E, H and E x H; the executor
  case's unserved exact 60 Hz row and Prague 60 Hz; controls: jittered 1 ms fits and 1 MiB on the 1 ms path, exact
  1 ms 1 MiB, the 750 us served and unserved rows, served 500 us.
- Gates fixed from HEAD: 60 Hz exact and jittered drops at most 114 and 138 and rate at 98% of HEAD's 11.97 and 11.92
  or more; the 50 us host's 70 and the pinned cap's 0 the target; every control row byte-identical (rate, drops,
  first); `[congestion]` (the 600-row grid) and the executor case pass. E lands alone (version 17) with all met.
  E x H is judged on the 60 Hz rows against the same bounds (H's own other misses stand apart).
- Predictions: E's first lesson before the first loss on both 60 Hz rows, at most 20 drops each, rate at 98% or more;
  E x H at most HEAD's drops; controls identical.

## Results (`build/track-c-span-first-reading-trace.diff`; HEAD reproduces every held row to the digit)

MB/s (drops), 60 Hz exact unserved, exact served, jittered served; first lesson in s:
- HEAD 11.97 (114), 11.96 (107), 11.92 (138); lessons at 2.671, 2.767, 3.059 (after the loss).
- **E 11.95 (8), 11.96 (8), 11.78 (99)**: two-turn readings at 1.988 and 2.067 s, lessons at 2.054 and 2.133 s on
  the exact hosts; the jittered host reads at 2.740 s, still after its loss. The 50 us host on this path drops 70.
- H 11.94 (177), 11.93 (197), 11.93 (220); E x H 11.39 (104), 11.38 (125), 11.85 (132).
- Controls byte-identical under E: jittered 1 ms fits 118.93/0 and 1 MiB 117.26/0, exact 1 ms 1 MiB 120.54/128,
  750 us unserved 130 and served 186 first drops, served 500 us 132 and unserved 47.
- Grid (`[.grid]`, 400 rows): 394 identical; the six 100 Mbit/s 60 Hz 512 KiB rows on 1, 2 and 20 ms paths drop
  879 against 881 and 453 against 472 with one reduction fewer, NewReno's 20 ms row 91.33% against 86.81%.
  `[congestion]` and the executor case pass under E.

E meets this note's gates (drops at most HEAD's, rates 99.8, 100.0 and 98.8% of HEAD's), but not the held cross
gate's 11.92 on the jittered row: -1.18%. Its prediction missed there (99 drops, not 20 or fewer). Traced after the
run: the jittered reading (2.740 s) and lesson (2.957 s) land inside the loss episode, and a cut after the lesson
leaves the cap at 198,720 where HEAD's later lesson keeps 204,608, regrown a datagram a round (corrected: first
written as stands only after the loss). **E x H misses** (exact rates 95.2%, served exact 125 drops against 107); H
stays held. E lands as congestion version 17 with that jittered rate cost open, first in Next.

## Landed: congestion version 17

`first_drain_turns` (eight send quanta of turns, two to eight) sets the standing turns `TurnDrain` counts before its
first reading; versions up to 16 count eight. Linux release: `[congestion]`, the executor case and all of
crd-net-tests pass (1,324 cases, 8 skipped); the grid equals arm E's to the row; the guards (19), the congestion,
QUIC connection and recovery corpora replay, and 200 s of libFuzzer on each (212,737, 7,456 and 233,140 runs) find
nothing; MSVC win-debug builds and passes the controller case. New checks: the 60 Hz exact rows' first slow start
at or under the 50 us host's (version 16 fails them, 114 and 107 against 67), the jittered one at or under
version 16's; at the controller, hosts of 750 us and 1 ms identical to version 16, 2 and 4 ms no worse, 60 Hz with
fewer drops and reductions.

## Next

1. CI: a complete run for 1a370d031 onward (the macOS fix's first hosted proof), the run that carries win-tidy and
   MSVC on `kAsksByDefault`, 47639041061's required-result job, 47668094613 and 47651431097. Fix any red first.
2. Regression, rule first: the jittered 60 Hz row's 11.78 against 11.92 MB/s (the cut after its lesson, from the
   held `scratch/e1` traces) before anything else; H beside version 17 (95.2% exact 60 Hz rate, 125 served drops against 107); the jittered
   60 Hz host's stands only after its loss (99 against the 50 us host's 70); H under S x H's gates plus the 1.5 ms
   rows; H's 1.12% pinned 60 Hz jittered cost; cause (2) under H on a 2.5 ms jittered row. Carried: the served
   500 us premise, jittered 1 ms 1 MiB's late first lesson, S x H's unrun gates. Owed by version 17: exact and
   jittered 2, 4 and 8 ms hosts on a path where the lesson fires (the controller case's 2 and 4 ms runs may never be
   taught) and Prague 60 Hz, version 16 against 17.
3. Rotation (next slot): the startup chain, then the coarse host's fair share on a shared bottleneck; ACK_FREQUENCY's
   default items as the ask-default note's Next 4.
