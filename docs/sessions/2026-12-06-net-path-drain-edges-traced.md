# 2026-12-06: NET-PATH, the turn drain's under-read traced to its counted turns

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[Prague note](2026-12-06-net-path-prague-creep-cycles.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY AND
GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix: 47635552720
passed (61c45b5a onward); 47639041061's macOS lane is running; every push run since a48f31604 was cancelled.

**The cap as the independent variable** (held `CRD_PIN_CAP` pins `turn_burst`'s cap from the first turn; trace off,
HEAD reproduces to the digit). Exact 2 ms fits, then jittered 2 ms fits, 2 ms 1 MiB, 3 ms fits, 3 ms 1 MiB, MB/s;
no pinned row drops or reduces:

| cap | exact 2 ms fits | jittered rows |
|---|---|---|
| HEAD | 111.7 (67 drops) | 91.8, 90.4, 82.1, 81.8 |
| 100,000 / 110,000 / 120,000 | 96.0 / 106.2 / 116.0 | 95.9, 96.3, 96.2, 95.9 / **105.9, 105.8, 105.7, 104.8** / 115.8, 115.6, 95.2, 107.7 |
| 125,000 / 130,000 to 160,000 | 120.4 / 120.5 | 120.2, 120.1, 95.0, 109.1 / about 120, 120, 95, 108.5 |

A pin of 110,000 meets all four jittered gates (99.3, 105.1, 101.0, 89.6; 2 ms 1 MiB by 0.6%), so the cap's value is
a lever there; the pin is no candidate (exact 2 ms fits 106.2 against 111.7; the kept 1 ms and 750 us rows were not
run pinned). Jittered 3 ms fits is not monotone in the cap: 96.2, 105.7, 95.2, about 95 to 160,000, and 113.4 with no
lesson (arm S below). A cap past the link loses no rate on exact 2 ms fits, so the last Next 2's premise was wrong:
past it credit binds 50 to 67 of 139 turns over a 313 to 347 KB queue and the link idles 2 ms of 139; under HEAD's
lesson cap (108,928, then 111,872) the link idles on 146 of 150 measured turns, 9.8 ms (traced past the half only).

**Why the lesson under-reads** (held `CRD_DRAIN` prints each ACK instant):

- Exact 2 ms fits: every counted instant reads 122,694 to 125,120 bytes except the last of each standing run
  (61,663, 61,664, 89,464, 62,266): the queue ran out inside that turn; the next instant comes 2 to 3 ms later and
  does not stand. Two such edges in eight made the means 109,239 and 112,437 against the link's 125,000.
- Jittered 3 ms fits: before the second lesson the counted instants read 76,544 to 167,808, mostly 83,904 to 86,848,
  the cap itself, with the link idle on 200 of 204 turns: heads stand half a turn over the base from the jittered
  turns alone, so the drain reads the sender's own turns (lesson 85,376; the first, 78,016, inferred the same).

**Arm S, rule and prediction committed first (2e9e8137):** a turn counts only when the heads before, at and after it
stood past both ends' waits (`past_waits`). It bundled the edge rule with `past_waits`, and `past_waits` alone removed
the lessons, so the edge rule is still untested. **Missed, held** (`build/track-c-drain-edges-held.diff`): it read as
version 12, jittered 98.2 (69 drops), 99.6 (69), 113.4, 106.9; exact 2 ms 103.3 and 106.1 against 111.7 and 117.3;
the kept 1 ms rows 100.6 against 118.9 and 53 drops against 0; 19 version 13 checks fail. Exact 2 ms fits without a
lesson loses its rate after the first slow start's 67 drops and reduction; no pinned cap drops. Tree rebuilt from HEAD.

## Next

1. CI: 47639041061's macOS lane (Apple Clang's first crd-net tests; fine-wait times), then the first finished run
   holding a48f31604 (version 16). Fix every red first.
2. The regression, each arm's rule and prediction committed first: (a) the cap band's width (100,000 to 125,000 finer,
   and past 160,000) and what flips 3 ms fits between 110,000 and 120,000 (credit lumps per turn), which sets what a
   correct lesson reads; (b) arm E, the edge rule alone; (c) a standing-queue proof jittered turns cannot fake; (d) the
   first slow start's drops a pinned cap avoids; then the stamped 1 ms row, a stamped `past_waits` bound and the
   turn-wait bound for a peer without the extension.
3. Rotation: ACK_FREQUENCY default (Prague's earlier creep asking, BBR's window, `ack_every`, a late mark's datagram,
   a board round, the CPU clause); then the version 13 note's Next 3.
4. macOS, once green: the stream host's kqueue ready set; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
