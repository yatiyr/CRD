# 2026-12-06: NET-PATH, the lossless row's standing queue is HyStart++'s exit

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the [lossy rows note](2026-12-06-net-path-lossy-rows-per-run.md)'s Next 2
(the first bulk-gap item: the lossless row's 78 ms standing queue). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-debug and -release, `unshare -Urn`; no cloud
machine; no engine code changed. **CI:** nothing to fix (47583801356 has no failed job, 19 running; 47590404106
pending).

**Cause.** No loss ends slow start on the 1 Gbit/s, 20 ms, 100,000-datagram row, so RFC 9406 does: the threshold at
the close (15.3 MB, 20.6 MB without offload, 0 reductions) is CSS's exit. A round's first packet queues behind the
rest of the round before, so a round's minimum RTT is the queue that round left; the 4 ms rise shows in the round
after the first whose window passes the BDP plus 4 ms of the link (W), entering CSS between 2W and 4W, which then
grows at most 1.25^5 in five round ends. The engine is the RFC's and stays.

**Landed:**
- A simulator case (`test_congestion.cpp`, the bottleneck fixture at 100 and 400 Mbit/s, 20 ms, a 64 MiB queue,
  NewReno and CUBIC): CSS entry within [2W, 4W + 8 datagrams], no return to slow start, exit above entry and at most
  1.25^5 of it, at least four path round trips in CSS, no drop and no reduction. HEAD enters at 3.07 and 2.81 BDPs and
  leaves at 3.03 and 3.05 times its entry. The case's first entry bound, one doubling (2W), was written before the run
  and failed on HEAD (768,300 > 600,000; 2,813,100 > 2,400,000): it missed that round of lag; the comment records it.
- `quic_board.py`: the per-run table now reads every `--netem` link, a lossless one too (response-function cells n/a),
  with each sender's smoothed RTT at the close; `test_quic_board.py` 30 cases, `crd-net-quic-board-link` and `-check`
  pass.

**Board, lossless, 3 rounds** (8 and 64 MiB; per run, medians; window KiB and smoothed RTT ms at the close at 64 MiB):
- crd-net 29.4 and 79.0 MiB/s, 20,453 KiB, 62.6 ms; no offload 29.2 and 78.2, 20,802, 61.8.
- msquic 30.5 and 84.1, 33,679 KiB, 70.8 ms; it reports 0 declared and 104 spurious losses (no drop). Its
  HyStart is off by default (`QUIC_DEFAULT_HYSTART_ENABLED`), so its slow start runs on to a 65% larger window and an
  8 ms longer queue: the peer stands more queue, not less. The wall gap (6% at 64 MiB) is the ACK bytes already traced
  (the written-ACK arm, the asking default).
- An earlier 3-round run of the same row: crd-net 15.3 MB and 69.5 ms; at 1 Gbit/s 2W to 4W is 6 to 12 MB, which its
  entries (at least 5.0 and 6.8 MB) meet or fall under by at most a sixth, the host's trains leaving queues a fluid
  link does not.

## Next

1. CI: 47583801356's last jobs and 47590404106 (MSVC, ARM64, clang, ASan, TSan, tidy; the asking `lowered >= 4` bound
   has no margin).
2. Bulk gap (second batch of its turn): the jittered host's onset at 0.97 ms; SCReAM's low mode; the repair row from
   108 KiB; the 0.95 ms fits row's 68 drops. Then the written-ACK arm against the fixed bounds, with its gates and the
   flag deleted, and a lost-report case only the ride repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip,
   `immediates` at padding 40, the feed-trace note's Next 2 to 4.
3. Rotation: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
