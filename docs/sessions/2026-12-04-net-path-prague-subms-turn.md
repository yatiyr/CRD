# 2026-12-04: NET-PATH, Prague's train cap on a host turning finer than a millisecond, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the carried Prague item (Next 2 of
[the coarse-turn note](2026-12-04-net-path-coarse-turn.md)). The drain and slow-start items had two batches without
a new oracle, so this batch took this item.
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release); no cloud machine. The engine is unchanged. The arm's diff is kept outside the tree
(`~/cerid-track-c-build/arms/2026-12-04-prague-v12-subms-turn.diff`).

**CI:** nothing to fix. 47342913403 (5ce9fdf1) is still running with no failed job (20 jobs unfinished), so its
win-debug `diag10c` result is still the open read.

## Arm (congestion interface version 12)

Prague keeps the train cap and bursts the host's turn wherever that turn's whole datagrams at its pace pass its own
250 us burst. An exact-timer host's turn is its own release gap, and a turn of 250 us or less never passes. Below,
"share" is the share of the link over 5 s unless a row says otherwise, and "first" is drops in the first slow start.
- Gains:
  - Jittered 1 ms host, 1 Gbit/s, 2 ms, 1 MiB: 77.2 to 118.6 MB/s. Drops stay at 46 and the one reduction goes. The
    exact 1 ms Prague host drops 30, NewReno's jittered host 53.
  - L4S step, 1 Gbit/s: 500 us host 76.9% to 99.5%, 750 us host 51.9% to 99.0%, both without loss.
  - 32 KiB drop-tail queues: +4.0 to +17.7 points, at NewReno's 20 to 21 drops.
- Kept: exact-timer and 250 us hosts are bit-identical, including 2.5 MB/s exact hosts. A NewReno-to-Prague swap at
  900 us keeps no cap at the swap (Prague has no smoothed RTT yet) and relearns it to 112,800 bytes.
- 1 Gbit/s, 36 rows of 300 us to 1 ms over 32 KiB to 512 KiB queues: total share +4.7 points a row. Prague now matches
  NewReno (294,573 against 293,812 basis points; drops 12,718 against 12,917). 16 rows fall more than 0.1 point
  against version 11, but they scatter both ways around NewReno, as the shared 1 ms column already does.
- 100 Mbit/s, 30 s, 500 to 900 us turns, 128 and 256 KiB: first slow start loses more. Over 12 rows Prague drops
  1,895 there, against NewReno's 1,374 and version 11's 808. No cap was forgotten mid-flow (0 flips).
- Connection, 100 Mbit/s, 1 ms jittered: 0 to 281 drops. The exact 1 ms Prague host on HEAD already drops 178 over
  the transfer, against NewReno's 90 and CUBIC's 93 (not split by phase; the bottleneck fixture's 1 ms rows show no
  slow-start excess, 140 against NewReno's 138 and 131).
- Arm 2 sized the turn burst at NewReno's 125% gain in place of Prague's 200% slow-start gain, ungated: no
  sub-millisecond row moved, and the 60 Hz connection row went from 222 drops and 1 reduction to 319 and 2. Rejected.

## Next

1. Prague's drops on a coarse host at 100 Mbit/s (exact 1 ms connection row: 178 against NewReno's 90). Split them by
   phase on HEAD, explain why the two fixtures disagree at 1 ms, then land version 12 against that oracle. The kept
   diff still holds the MEASURE cases and lacks the line-635 exemption for version 11's Prague arm, the swap case and a
   fuzz assertion between 250 us and 1 ms.
2. CI: read 47342913403 and the first finished run holding 6706bc9c, 0d249bac, 77834d36, 4d9951db or dc95db23,
   including win-debug `diag10c`.
3. Carried: the slow-start window held to the flight a burst leaves, then the drain rule; the bulk gap against msquic
   (the per-packet send body). RFC 9002 section 7.8's storage is closed (2026-12-02, `CongestionHold::Storage`).
