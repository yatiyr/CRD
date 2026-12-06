# 2026-12-06: NET-PATH, the lossy board rows read run by run

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the [board link note](2026-12-06-net-path-board-link-ifb.md)'s Next 2.
User decision on record (2026-11-01): "I WANT NETWORK PART TO BE COMPLETE AND PROPERLY DONE AND GOLD STANDARD AND
ELITE". WSL2 linux-gcc-release, `unshare -Urn`; no cloud machine. **CI:** nothing to fix (47570884197 passed; 47583801356,
the first run holding d6cd33f2 onward, has no failed job and 19 running). No engine code changed.

**Landed** (board only, `test_quic_board.py` 29 cases, `crd-net-quic-board-link` and `-check` pass):
- f2d6d6c66: over a lossy `--netem` link the board reads each bulk run on its own. The old wall column is the least-CPU
  round's slope between two runs, which a handful of losses makes noise (the 0.01% row's 553 MiB/s on a 1 Gbit/s
  link). Per arm, the medians of the rounds: wall rate at each size, that over the AIMD response function
  (sqrt(3/(2p)) data datagrams a 20 ms round trip), data losses (netem's drops in the client's datagram share) and the
  sender's reductions per data loss. `Link` parses netem's delay; `check()` returns its drops.
- a280a3f3d: msquic's board client reports its sender from `QUIC_STATISTICS_V2` as the connection shuts down
  (`SendCongestionCount`, `SendCongestionWindow`, `Rtt`, suspected less spurious lost, spurious); the table adds
  each sender's declared and spurious losses and its window at the close.
- Fixed in the commits before the runs: a 1% reading is real when above 1.3 times the response function at both sizes;
  an RFC 9002 sender reduces 0.7 to 1.0 times a data loss there; the 0.01% row is read at 1,360 MiB (about 100 losses),
  where a sender holding the response function reads 0.85 to 1.3 times it.

**1%, 4 and 32 MiB** (three boards, 5, 5 and 3 rounds; over the response function at 4 and 32 MiB, reductions per
data loss at 32 MiB):
- crd-net 1.04 to 1.20 and 1.05 to 1.07, 0.85 to 0.89; at 32 MiB its no-offload arm and its client against msquic's
  server read the same (1.05 to 1.09, 0.85 to 0.89).
- msquic 1.07 to 1.15 and 1.96 to 3.92, **0.54 and 0.61** (the first board had no statistics); msquic's client
  against crd-net's server 1.05 to 1.18 and 1.93 to 3.00, 0.64. Its own declared losses (234, 241, 235) match netem's estimate (232, 246, 235); spurious 0 or 1.
- Window at the close (third board): crd-net 23.0 KiB (the response function's sawtooth peak, 4/3 of its 17 KiB
  mean), msquic 69.4 KiB.
- So the reading is not real at 4 MiB and is at 32 MiB: msquic's sender reduces below an RFC 9002 sender's rate per
  loss (`SendCongestionCount`, one per congestion event, cubic.c line 288) and its window grows past the AIMD
  response through the run. The gap is msquic's sender running above the TCP-friendly rate; crd-net holds RFC 9438's
  Reno-friendly response at both sizes. No crd-net change; msquic's code is not traced further (third party).

**0.01%, 64 and 1,360 MiB** (3 rounds; at 1,360 MiB): crd-net 10.29 MiB/s, 1.24 times the response function, 102
data losses, 0.94 reductions each, window 230 KiB (no offload 1.22, 1.02); msquic 6.72 MiB/s, **0.80**, 1.46
reductions per loss with 309 spurious losses beside 102 declared (16 ACKs a MiB, one per 46 data datagrams). At
64 MiB every arm reads 8.6 to 9.8 times the response function: slow start, a handful of losses.

## Next

1. CI: 47583801356 (d6cd33f2 to eb066f8c: MSVC, ARM64, clang, ASan, TSan, tidy; the asking `lowered >= 4` bound
   has no margin).
2. Bulk gap (its turn): the lossless row's 78 ms standing queue on the new link; the jittered host's onset at
   0.97 ms; SCReAM's low mode; the repair row from 108 KiB; the 0.95 ms fits row's 68 drops. Then the written-ACK arm
   against the fixed bounds, with its gates and the flag deleted, and a lost-report case only the ride repairs.
   Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
3. Rotation: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
