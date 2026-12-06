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
