# 2026-12-06: NET-PATH, the lossless row's slow start, traced

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the [lossy rows note](2026-12-06-net-path-lossy-rows-per-run.md)'s Next 2
(the lossless row's 78 ms standing queue). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-debug and -release, `unshare -Urn`; no cloud machine; no engine
change. **CI:** nothing to fix (47583801356 has no failed job, 19 running; 47590404106 pending).

**Landed** (e17289d95 and its correction):
- Simulator case (`test_congestion.cpp`, 100 and 400 Mbit/s, 20 ms, 64 MiB queue, NewReno and CUBIC): with no loss
  RFC 9406's CSS begins the round after a window passes the BDP plus 4 ms of the link (W), between 2W and 4W plus 8
  datagrams, never returns to slow start, and leaves at most 1.25^5 above its entry after four round trips, with no
  drop. HEAD enters at 3.07 and 2.81 BDPs and leaves at 3.03 and 3.05 times that. The first bound, one doubling (2W),
  was written before the run and failed on HEAD by that round of lag. Teeth: `kHystartCssRounds` 6 fails the 1.25^5
  bound in all four arms.
- `quic_board.py`: the per-run table reads every `--netem` link, a lossless one too, with each sender's smoothed RTT
  at the close; 30 Python cases, `crd-net-quic-board-link` and `-check` pass.

**Board, lossless, 3 rounds, 64 MiB at the close:** crd-net 79.0 MiB/s, 20,453 KiB, 62.6 ms (no offload 78.2,
20,802, 61.8); msquic 84.1, 33,679 KiB, 70.8 ms, HyStart off by default (`QUIC_DEFAULT_HYSTART_ENABLED`).

**Trace** (an env-gated print per round and at each CSS entry, in the WSL mirror only, removed; its run not measured):
- Both crd-net senders enter CSS at 6.03 and 6.08 MB (round minimum 28.9 against 20.7 ms): inside 2W to 4W.
- From a 1.39 MB window on the data runs out every round (stream credit or send buffer: `on_app_limited` does not
  separate them). The queue then drains, the next round's minimum (22.5, 23.4 ms) falls under the baseline and slow
  start resumes, as RFC 9406 section 4.3 expects of an application-limited sender.
- The second entry (9.3, 9.5 MB) flips back to slow start 11 and 10 times within 0.4 ms of its own round (each sample
  that lowers the round's running minimum is under the baseline that round set), 0.10 to 0.13 MB of a 2.3 MB round's
  growth; the round then stays in CSS.
- The window reaches 21 to 23 MB in the resumed slow-start rounds whose data ran out, the flight peaking at 15.4 and
  17.7 MB (the pacer's holds keep growth on, RFC 9002 section 7.8). The earlier reading, a CSS exit from a 5 MB entry,
  is withdrawn.

## Next

1. The window grown in rounds whose data ran out: first which limit ran it out (stream credit or send buffer), then
   the growth against RFC 9002 section 7.8; second the entry round's small flips (the baseline its own round set).
   Each with a simulator case from HEAD and the mechanism first, then the board.
2. CI: 47583801356's last jobs and 47592136804, the run holding e17289d9 (win-tidy for the new case, not run
   locally; the asking `lowered >= 4` bound has no margin).
3. Bulk gap: the jittered host's onset at 0.97 ms; SCReAM's low mode; the repair row from 108 KiB; the 0.95 ms fits
   row's 68 drops; then the written-ACK arm against the fixed bounds, with its gates and flag deleted, and a lost-report
   case only the ride repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace
   note's Next 2 to 4.
4. Rotation: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
