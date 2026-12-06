# 2026-12-06: NET-PATH, the turn drain's under-read traced to its counted turns

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[Prague note](2026-12-06-net-path-prague-creep-cycles.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY AND
GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix: 47635552720
passed (61c45b5a onward); 47639041061's macOS lane is running; every push run since a48f31604 was cancelled.

**The cap as the independent variable** (held `CRD_PIN_CAP` pins `turn_burst`'s cap from the first turn; trace off,
HEAD reproduces to the digit). MB/s, no drop and no reduction on any pinned row:

| cap | 2 ms fits, exact | 2 ms fits, jittered | 2 ms 1 MiB, j. | 3 ms fits, j. | 3 ms 1 MiB, j. |
|---|---|---|---|---|---|
| HEAD | 111.7 (67 drops) | 91.8 | 90.4 | 82.1 | 81.8 |
| 110,000 | 106.2 | 105.9 | 105.8 | 105.7 | 104.8 |
| 125,000 | 120.4 | 120.2 | 120.1 | 95.0 | 109.1 |
| 130,000 to 160,000 | 120.5 | 120.1 | 119.9 | 94.9 to 95.3 | 108.1 to 108.8 |

So a cap past the link loses no rate: the premise of the last Next 2 was wrong (arm P's and arm K's 103 came with
their own dynamics, not the cap's size). Past the link, credit binds 50 to 67 of 139 turns with a 313 to 347 KB
queue and the link idles 2 ms of 139; HEAD's lesson cap (108,928, then 111,872) binds every turn and the link idles 146
of 150 turns, 9.8 ms. No fixed cap meets the 3 ms fits bound (101.0): pinned at 125,000 its link idles 62 of 176
turns, credit binds 41 and the data runs out 16, so that row has a second limiter.

**Why the lesson under-reads** (held `CRD_DRAIN` prints each ACK instant):

- Exact 2 ms fits: every counted instant reads 122,694 to 125,120 bytes except the last of each standing run
  (61,663, 61,664, 89,464, 62,266): the queue ran out inside that turn, and the next instant comes 2 to 3 ms later and
  does not stand. Two such edges in eight made the means 109,239 and 112,437 against the link's 125,000.
- Jittered 3 ms fits: the counted instants read 83,904 to 86,848, the cap itself, with the link idle on 200 of 204
  turns: the heads stand half a turn over the base from the jittered turns alone, so the drain reads the sender's own
  turns and every probe one datagram past it is cut back (lessons 78,016 and 85,376).

**Arm S (one arm), rule and prediction written before its run:** a turn's bytes count only when the heads at it, at
the instant before and at the instant after all stood past both ends' turn waits (`past_waits`, as version 16 asks of
a small drain). Predicted: exact 2 ms fits' lesson reads at least 122,000 or none is taught; the jittered rows' lessons
come only from a real queue; 3 ms fits jittered still misses 101.0 (95 at best, the pinned ceiling). Gates unchanged
from the pair-drain note: 99.3, 105.1, 101.0, 89.6 MB/s with at most 67, 18, 0, 0 drops, and version 13's two kept rows.
