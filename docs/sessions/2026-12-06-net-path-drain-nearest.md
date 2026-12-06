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
