# 2026-12-06: NET-PATH, a credit-held slow start: the sender's waits traced, the case restated against its reference

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two (the
[least-RTT note](2026-12-06-net-path-receive-window-least-rtt.md)'s Next 2). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug; no cloud machine; no
engine change. The WSL mirror and release tree were first rebuilt from HEAD (last note's Next 0). **CI:** nothing to
fix; 35bbe059 still has no completed hosted run (47598512134 was cancelled; 47600255364, holding it, is pending).

**Trace** (a hidden test case, removed; `build/track-c-credit-trace.diff`): credit-held time is the client's fresh bytes
within a datagram of `min(stream, connection credit)`. Whole-transfer rates.
- Deep-buffer row (10 Mbit/s, 50 ms, buffer 8 path BDPs, 16 KiB tuned to 16 MiB): the sender sat on credit 8.5 to 17.4%
  of the run, 11 or 12 waits, the longest 125 to 404 ms (repairs after the first drops). A first window of 16 MiB: 0.
- ACK frequency 100 ms row: 2.3 to 3.1%, three waits; the long one (174 ms) follows the first drops, and HyStart++'s
  cautious phase starts at window = flight (731,840 against 727,497). Credit is not that row's cause.
- HyStart++ on, deep buffer: in slow start the tuned window doubles one step behind the sender, seven waits of 2 to
  79 ms (latest RTT rising 59 to 109 ms across them), and RFC 7661's allowance grows the window to 1.56 times the
  credit-held flight. The cautious phase starts at 1,648 ms from 370,652 bytes against the never-limited run's 1,395 ms
  from 193,088 (1.01 times its flight). Its 1.25^5 then reaches 717,635 bytes in flight against 562,500 of capacity:
  106 and 128 drops against 2 and 4. CUBIC and NewReno are alike; HyStart++ off, tuning drops fewer (230 to 318 against
  386 to 574).
- Buffer sweep: the never-limited run overflows too at 4 and 6 BDPs (62 and 88 drops), so drops are not the metric; the
  tuned start stays at 1.56 times. 12 and 16 BDPs exceed the fixture's 512 datagrams in transit (`kFlights`).
- First-window sweep: 64 KiB behaves as 16 KiB; 256 KiB starts the cautious phase at 1.01 times, as the reference does.

**Landed** (`test_quic_congestion.cpp`): "a stream's receive window tuned from 16 KiB over a deep buffer keeps the rate
of a window that never holds the sender, in the same run". Bounds from the mechanism, before any arm: the tuned run
loses at most its seven slow-start waits (under 0.3 s of about 7 s: 96%), stops at 4 MiB (the first doubling past four
times the path and full buffer), and the reference never waits. HEAD: 98.0 to 98.1%, peak 2 MiB, 11 to 12 waits.
Release `[quic-connection]` 215 cases pass. The rule for the receive-window change, recorded with HEAD's values: the
tuned run starts its cautious phase at the reference's window over flight (1.01), the reference runs byte for byte.

## Next

1. CI: the first completed run holding 35bbe059 (MSVC slot size, ARM64, clang-cl, ASan, TSan, tidy); then 47583801356's
   last 2 jobs.
2. Rotation, other item (due): ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
3. Bulk gap (its turn): a receive window that keeps ahead of the peer's slow start (Linux's `tcp_rcv_space_adjust`
   grows by twice the read rate's rise; read it first) against the rule above. Then the least-RTT note's carried items:
   crd-net's 77 to 79 MiB/s against msquic's 84 at 1 Gbit/s, the 2 MiB no-offload miss, the jittered onset at 0.97 ms,
   SCReAM's low mode, the repair row from 108 KiB, the 0.95 ms fits row's 68 drops, the written-ACK arm against the
   fixed bounds (its gates and flag deleted), a lost-report case only the ride repairs, HEAD's 787 ACKs, the 4 ms lost
   dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4, and the fixture's `kFlights` past 12 BDPs.
4. The startup chain, carried from the [version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, every item.
5. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it, read from its source first.
