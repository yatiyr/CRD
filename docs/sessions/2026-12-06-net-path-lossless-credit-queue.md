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
tuning steps, inferred from the flights: `send_limit` was not read). Late, the connection credit (2.4 to 25 ms) and
the stream credit (32 and 56 ms, with 2 MB of connection credit left). MAX_DATA rises in 8.4 MB steps, so the credit
in use sits between half and all of the 16 MiB window. The largest flight at a runs-out is 14.8 MB (the print fired
only at a change of cause, so not the peak); the window ends at 18.4 MB.

**The queue follows the credit.** Prediction, written before the sweep: close sRTT about 20 ms plus (credit in use less
2.5 MB) over 125 MB/s, the credit between half and all of 16 times `--window`. Lossless board, 2 rounds, 64 MiB:

| `--window` | predicted ms | crd-net sRTT ms (no offload) | msquic ms | crd-net MiB/s | msquic MiB/s |
|---|---|---|---|---|---|
| 256 KiB | 20 to 33 | 26.3 (27.1) | 30.4 | 76.8 | 76.3 |
| 512 KiB | 34 to 67 | 39.1 (37.0) | 38.0 | 78.1 | 84.0 |
| 1 MiB | 67 to 134 | 78.0 (73.8) | 68.1 | 78.9 | 84.3 |
| 2 MiB (stream cap 16 MiB) | 67 to 134 | 107.4 (56.1) | 136.2 | 78.9 | 84.5 |

crd-net's rate is flat across an eightfold credit (76.8 to 78.9 MiB/s), so its queue buys it nothing; msquic's is not
(76.3 at 256 KiB, 84.0 to 84.5 above), two rounds each. One miss: the 2 MiB no-offload arm closed at 56.1 ms with a
15.0 MB window, under the predicted 67 ms. Both stacks build the queue.

**Judged:** RFC 9002 section 7.8's growth above the flight (10 to 18 MB) is RFC 7661's half-window rule, already held
by `QUIC congestion: a flight the peer's credit or the application holds under half the window...` (at most three
times the flight); here it costs nothing, since the flight, not the window, sets the queue. The entry round's flips
are RFC 9406 section 4.2 as written (read from the RFC text: the check follows each CSS ACK's sample, for rounds with
N_RTT_SAMPLE samples, and a partial entry round counts as a CSS round), as `congestion.cpp` does it. No change.

## Next

1. Rotation (due; the startup chain's turn): the 750 us and 500 us polled hosts' first slow start at or under the 50 us
   host's drops.
2. Bulk gap: the receive window tuned to the path (this row's queue lever; msquic's 10% at 256 KiB says size it from the
   path, not small); crd-net's 77 to 79 MiB/s on a 1 Gbit/s link against msquic's 84; the 2 MiB no-offload miss; the
   jittered host's onset at 0.97 ms; SCReAM's low mode; the repair row from 108 KiB; the 0.95 ms fits row's 68 drops;
   then the written-ACK arm against the fixed bounds, its gates and flag deleted, and a lost-report case only the ride
   repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
3. CI: 47583801356's last jobs, then the first run holding e17289d9 (the asking `lowered >= 4` bound has no margin).
4. NET-DEBUG: per-cause blocked time (stream credit, connection credit, send buffer, application, pacer, window), as
   msquic's stream statistics report it, read from its pinned source first; the board reads it.
5. Rotation, later: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
