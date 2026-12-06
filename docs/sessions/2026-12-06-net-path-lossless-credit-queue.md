# 2026-12-06: NET-PATH, the lossless row's queue is the peer's credit

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the [slow-start exit note](2026-12-06-net-path-lossless-slow-start-exit.md)'s
Next 1. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!"
WSL2 linux-gcc-release, `unshare -Urn`; no cloud machine; no engine change. **CI:** nothing to fix (47583801356 has no
failed job, 17 running; 47592136804 was cancelled). LLVM 22 tidy on `test_congestion.cpp` (e17289d9's case): clean.

**Which limit ran the data out** (an env-gated print at `gate_data`'s dry site, in the WSL mirror only, removed and
rebuilt; one round, its run not measured): every cause is present, by phase. Early, the stream credit (stalls of 7.7,
1.7, 4.1 and 24 ms) alternates with the send buffer (flights 1.10, 2.19, 4.43, 9.08 MB, about its 1, 2, 4, 8 MiB
tuning steps, its writer not yet refilled). Late, the connection credit (2.4 to 25 ms) and the stream credit (32 and
56 ms, with 2 MB of connection credit left). MAX_DATA rises in 8.4 MB steps, so the credit in use sits between half
and all of the 16 MiB window. The flight peaks at 14.8 MB; the window ends at 18.4 MB.

**The queue follows the credit.** Prediction, written before the sweep: close sRTT about 20 ms plus (credit in use less
2.5 MB) over 125 MB/s, the credit between half and all of 16 times `--window`. Lossless board, 2 rounds, 64 MiB:

| `--window` | predicted ms | crd-net sRTT ms (no offload) | msquic ms | crd-net MiB/s | msquic MiB/s |
|---|---|---|---|---|---|
| 256 KiB | 20 to 33 | 26.3 (27.1) | 30.4 | 76.8 | 76.3 |
| 512 KiB | 34 to 67 | 39.1 (37.0) | 38.0 | 78.1 | 84.0 |
| 1 MiB | 67 to 134 | 78.0 (73.8) | 68.1 | 78.9 | 84.3 |
| 2 MiB (stream cap 16 MiB) | 67 to 134 | 107.4 (56.1) | 136.2 | 78.9 | 84.5 |

The rate is flat across an eightfold credit: the queue buys nothing, and both stacks build the same one.

**Judged:** RFC 9002 section 7.8's growth above the flight (10 to 18 MB) is RFC 7661's half-window rule, already held
by `QUIC congestion: a flight the peer's credit or the application holds under half the window...` (at most three
times the flight); here it costs nothing, since the flight, not the window, sets the queue. The entry round's flips
are RFC 9406 section 4.2 as written (the CSS check per ACK once N_RTT_SAMPLE samples are in, the entry round included),
as `congestion.cpp` does it. No change.

## Next

1. Bulk gap: the receive window tuned to the path (the lever for this row's queue: a credit near the path's need); the
   flat 77 to 79 MiB/s on a 1 Gbit/s link (both stacks: find what bounds it); the jittered host's onset at 0.97 ms;
   SCReAM's low mode; the repair row from 108 KiB; the 0.95 ms fits row's 68 drops; then the written-ACK arm against
   the fixed bounds, its gates and flag deleted, and a lost-report case only the ride repairs. Carried: HEAD's 787
   ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
2. CI: 47583801356's last jobs, then the first run holding e17289d9 (the asking `lowered >= 4` bound has no margin).
3. NET-DEBUG: per-cause blocked time (stream credit, connection credit, send buffer, application, pacer, window), as
   msquic's stream statistics report it, read from its pinned source first; the board reads it.
4. Rotation: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
