# 2026-12-06: NET-PATH, the drain lesson's reading on a busy link, and the cap taught at the nearest datagram

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (the
[arm H note](2026-12-06-net-path-arm-h-misses-are-the-cap.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix:
47639041061 has 26 jobs finished and 6 running, none failed; 47651431097 and 47668094613 wait in preflight.

**Oracle: the bottleneck's departures** (each `D` mean joined to the link's departures over the eight turns its ACK
read). HEAD and H reproduce to the digit (exact 1 ms 1 MiB 120.54 and 119.99, 128 drops each). On that row H's means
are 124,752 to 124,942 bytes with the link busy (124,936 to 125,120 bytes a turn, idle 4 us or less of 8 ms): a busy
turn's 84.92 datagrams rounded down read 123,648 four times; nearest reads 125,120 every time. HEAD's one mean,
125,126, rounds to 125,120 either way. On the jittered 2 and 3 ms rows the link idles 1.5 to 3.3 ms of every 8 while
the means are counted (the known stand from jittered turns, not a queue); HEAD's 3 ms row's first lesson, 78,016, comes
from a mean of 78,752 (nearest 79,488).

## Arm C (rule and prediction, committed before its run)

Rule (versions 16 and later, the bytes path only, a drain over a send quantum): the trigger stays HEAD's
(`longest > turn_drain()`, rounded down); the cap a lesson teaches, here and on a drained probe's loss, is the mean at
the nearest whole datagram. A trigger at the next datagram (arm R) and so round-up's are refuted by R's grid; this is
the untested cell. A cap taught past a reading rounded down is taught again each round while the reading stays: the
cap holds at the nearest reading, which is the intent.

Prediction: exact 1 ms 1 MiB, HEAD with C identical (120.54, 128); H with C at least 119.99 and at most 128 drops, near
120.0 (a cap pinned at 125,000 read 120.01 under H), so C alone is not predicted to recover H's 0.46%. Jittered 2 ms
fits: HEAD and H with C identical to each (their lesson means round to their floors). Jittered 3 ms fits: the first
lesson teaches 79,488, rate at least 82.15. Jittered 1 ms fits and served 500 us (quantum path): identical. Gates for
any landing (a version 17 rule): every grid row C moves at 98% of HEAD's rate or more with no more drops, and
`[congestion],[net-path],[quic-connection]` pass on release.

## Arm C's result: predictions met, gate missed, held (`build/track-c-arm-c-trace.diff`, with the trace and H's switch)

- Rows (MB/s and drops; HEAD, C, H, H with C): exact 1 ms 1 MiB 120.54, 120.54, 119.99, 119.99, 128 each (H with C
  teaches 125,120 at 33 lessons, as the rule intends, and stays 0.46% under HEAD: HEAD's 120.54 comes from its cap
  reaching 131,008 past the link between lessons, not from the reading); jittered 2 ms fits 91.80, 91.80, 90.38,
  90.38; jittered 3 ms fits 82.15, 83.05, 82.15, 83.05 (+1.1%, first cap 79,488); jittered 1 ms fits 118.93, 118.93,
  118.80, 118.80; served jittered 500 us 120.25 (248 drops), unchanged by C.
- Grid: HEAD's grid reproduces batch h4's to the digit. C moves 9 rows, all 100 Mbit/s on the 60 Hz host (16,666 us
  turn, 512 KiB): rates identical, drops 881 to 885 and 889, 760 to 764 and 770, 472 to 478, reductions up by 1 to 4.
  A drain of 141.5 datagrams a turn rounded to nearest teaches a cap past the link, and each turn queues the excess:
  more drops, so the gate fails. Rounding down is the conservative reading by design; C is refuted as a landing.
- Cases: `[congestion],[net-path],[quic-connection]` pass with C (457 of 465, 8 skipped); with H and C the two known
  H failures stay (the dark-path tie and the served 500 us turn premise).
- Conclusion: the rounding is not H's lever. H's 0.46% on the exact row is the over-link cap HEAD reaches between
  lessons (a pin at 125,000 reads 119.96 for HEAD); judged by the phase oracle (the exact-timer host's rate there),
  that row's target is read next. Tree restored; release tree rebuilt from HEAD; the executor case passes (3,521,320).

## Next

1. CI: 47639041061's last 6 jobs, then 47668094613's macOS lane (the kqueue set's first run) and 47651431097.
2. Regression, rule first: the exact 1 ms 1 MiB row's phase oracle (the exact-timer host's rate, same path, same run)
   against H's 119.99, deciding whether HEAD's 120.54 is an over-link artefact; then H's 1 ms fits jittered 0.1%
   (trace its cap growth rounds), the dark-path tie and the served 500 us turn premise; a standing-queue proof that
   jittered turns cannot fake (the 2 and 3 ms rows count turns with the link idle 1.5 to 3.3 ms of 8).
3. Rotation (owed next): ACK_FREQUENCY on by default with its four connection tests. Every other carried item stays
   as the [arm H note](2026-12-06-net-path-arm-h-misses-are-the-cap.md)'s Next 3 lists it.
