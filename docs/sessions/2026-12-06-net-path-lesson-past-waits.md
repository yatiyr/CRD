# 2026-12-06: NET-PATH, the drain lesson licensed only past both ends' turn waits

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[drain note](2026-12-06-net-path-drain-nearest.md)'s Next 3: a standing-queue proof jittered turns cannot fake).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **CI:** nothing to fix: 47639041061 has 5 jobs running and none failed;
47651431097 and 47668094613 wait in preflight; 47678493360 was cancelled.

**What is new.** Arms R and C (rounding), D and D2 (stamps), DS and S (counting only past-waits stands) and the three
offline estimators all changed how the drain is read. With the cap pinned at 125,000 every missed row reads about 120
with no drop, so the lesson's licence, not its reading, is what this arm changes. Untested cell: HEAD's count and mean
unchanged (a mean per counted ACK instant, which on the 1 ms host come 1.12 to 1.75 ms apart, not per host turn),
and a drain over a send quantum taught only while the last head stands past both ends' turn waits, as version 16
already requires below a quantum. Under DS the 1 MiB jittered row's first past-waits head came at 1092 ms with 372 KB
queued and the cap at 201,664, and its queue took 20 ms more to reach the 524,288-byte buffer (the window and credit
bound its growth); DS had no reading then, HEAD's count has one.

## Arm L (rule and prediction, committed before its run)

Rule (a version 17 candidate): `turn_drain()` returns a drain over a quantum only while `past_waits()` holds; nothing
else changes. Prediction: jittered 1 ms 1 MiB cut at the first round end past 1092 ms, 0 drops, rate at or above 117.3
if the mean then reads 120,000 or more (the link busy under a standing queue); jittered 1 ms fits uncertain (a lesson
only if a head passes the waits, DS's at 1221 ms); the jittered 2 and 3 ms rows taught once, at their slow start's
queue, then never again from phase stands: rates above HEAD's (91.8, 90.4, 82.1, 81.8), drops up to version 12's 69
on the 2 ms rows; the 750 us rows' first slow start at risk (the lesson waits for a 1.875 ms queue); the quantum path
(served 500 us) identical. Gates (fixed from HEAD and the held phase oracle): jittered 2 ms fits, 2 ms 1 MiB, 3 ms fits,
3 ms 1 MiB at 99.3, 105.1, 101.0, 89.6 MB/s with at most 67, 18, 0, 0 drops; jittered 1 ms fits and 1 MiB at 118.9
and 117.3 with no drop; 750 us first slow start at or under HEAD's 186 served and 130 unserved; served 500 us 132 and
47; 60 Hz jittered 11.92 with at most 138 drops; every exact row at 98% of HEAD or more; the grid at 98% with no more
drops; `[congestion]` and the executor case pass. One arm; a missed gate holds it.
