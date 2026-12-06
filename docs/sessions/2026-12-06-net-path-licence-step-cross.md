# 2026-12-06: NET-PATH, the lesson's licence crossed with the receive window's step rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[fits-trap note](2026-12-06-net-path-fits-trap-and-span-reading.md)'s Next 3). User decision (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing
to fix: 47639041061 has 3 jobs running and none failed; 47668094613 and 47651431097 wait in preflight; 47681583044 was
cancelled and 47683141978 (4a22f1dda) is pending.

**Why a cross.** Two defects are known: the receive window's step trap (arm H, a rule) and the lesson's licence and
reading (arms S, latched DS, and L). Every arm so far was judged alone or beside D8, a diagnostic. One binary
(`build/track-c-span-reading-trace.diff`) runs {HEAD, S, L} x {HEAD's step, H}, with D8 as the control column.

## Rule, gates and prediction (fixed before the runs)

- Rows: the twelve traced rows (1, 2, 3 ms one way; fits and 1 MiB; exact and 5% jittered 1 ms turns), 60 Hz exact
  and jittered served, served 500 us exact and jittered, 750 us served and unserved; added: a 50 us host on the 1 ms
  fits and 1 MiB paths (the near-exact host the 1 MiB row's 120.54 against H's 119.99 is read against).
- Gates, the [arm L note](2026-12-06-net-path-lesson-past-waits.md)'s verbatim: jittered 2 ms fits, 2 ms 1 MiB,
  3 ms fits, 3 ms 1 MiB at 99.3, 105.1, 101.0, 89.6 MB/s with at most 67, 18, 0, 0 drops; jittered 1 ms fits and
  1 MiB at 118.9 and 117.3 with no drop; 750 us first slow start at or under HEAD's 186 served and 130 unserved;
  served 500 us 132 and 47; 60 Hz jittered 11.92 with at most 138 drops; every exact row at 98% of HEAD or more; the
  grid at 98% with no more drops; `[congestion]` and the executor case pass. A combination lands only with all met.
- Predictions. H on 60 Hz: identical first drops and at most HEAD's 114 and 138 drops, rate within 1% (its first slow
  start runs on half steps, which H leaves as HEAD's). S x H: jittered 1 ms fits at least 118.9 with 0 drops if DS's
  fits under-read was read inside the trap; the four 2 and 3 ms gates met (S met them alone); jittered 1 MiB missed
  (DS's first past-waits reading comes at 1,092 ms with 372,202 bytes queued). L x H: jittered 1 ms fits met (the
  trap was L's miss); jittered 1 MiB keeps drops (first lesson 181,056 to 186,944); 60 Hz jittered missed (no
  licence: the waits bound is 41.7 ms of queue). S and S x H on exact rows: HEAD's and H's (S is latched to irregular
  hosts): H's 120.2/0, 120.3/0, 120.3/0, 119.99/128, 3 ms identical. The 50 us host on 1 ms 1 MiB at or under 120.0:
  HEAD's 120.54 then reads past the near-exact host.
