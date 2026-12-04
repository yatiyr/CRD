# 2026-12-04: NET-PATH, the drain rule held to slow start, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the slow-start turn note](2026-12-04-net-path-slow-start-turn.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release); no cloud machine. No engine change landed; the arms and their counters were removed.

**CI:** 47305814979's attempt 2 was cancelled at 14:19:24Z by a newer push before any job ran, so the DX12 entry's
rerun note is corrected (`tests/support/diag/nonreproduced-failures.json`); 47342913403 (5ce9fdf1, holding 6706bc9c,
0d249bac and 77834d36) is still queued and is the next hosted win-debug run of `diag10c`.

## Arms (congestion interface version 12, one oracle: each 1 Gbit/s polled host drops at most the 50 us host's 344)

- Arm 1, a drain's loss short of the length before the growth taken as congestion in slow start only, and a loss of a
  packet sent before the recovery period began teaching the cap nothing: 750 us 544 to 461 drops, the jittered 500 us
  host 239 to 420; the grid's summed share fell 12.63 points over 400 rows, the 60 Hz rows up to 8.5 (CUBIC
  100 Mbit/s, 100 us, 256 KiB: 90.08% to 81.52%) and NewReno 1 Gbit/s, 100 us, 1 ms, 128 KiB 94.81% to 89.85%.
- Arm 2, the slow-start gate alone: 750 us 355 (red by 11); the grid's drops 288,669 to 287,337, three rows lose over
  0.1 point: NewReno 100 Mbit/s, 20 ms, 1 ms, 128 KiB 92.93% to 91.29%, CUBIC there 96.44 to 96.06 (its 50 us host
  97.03), NewReno 10 ms, 64 KiB 89.89 to 89.43. The 1 Gbit/s rows stay at HEAD's.
- Counters on every drain loss short of the length before (fired or not): the three rows' cost is one slow-start loss
  at 12,000 bytes against 13,200 before, their windows 5.9 and 12.0 MB over flights of 0.35 and 0.72 MB; the 750 us
  host's residue is an avoidance-phase drain loss (flight 1.19 times its drain-start flight). Flight growth over the
  drain reads 1.43 and 1.19 at 750 us against 1.06 to 1.12 on the rows, and the latest RTT is the polled host's turn
  (4.5 ms over a 110 us minimum): no reading separates them with margin, so neither arm landed.

## Next

1. CI: 47342913403 and the first finished run holding 6706bc9c, 0d249bac, 77834d36 or 4d9951db (win-debug `diag10c`).
2. The slow-start window held to the flight a burst leaves (the rows above: 5.9 and 12.0 MB over sub-MB flights), with
   a new oracle (2026-12-01's two variants failed), then the drain rule against it.
3. The operator's local-gate items: the bulk gap against msquic, RFC 9002 7.8 storage out of window growth.
