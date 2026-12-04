# 2026-12-04: NET-PATH, two trains a turn for the loopback board's server wakes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's follow-up (the server's wake per train). User decision
on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2
linux-gcc-release); no cloud machine. **CI first:** nothing to fix: 47228154795 has no failed job (8 still running,
win-asan among them); 47250751268 (a431b572) was cancelled and 47252401857 (b5e4678b) is pending.

## Measured (temporary counters and switches, not committed)

- What ended each send instant (1 GiB, 1 MiB windows): on HEAD the pacer, 17,106 of 17,153 (43.8 datagrams each).
  With a fine host's turn doubled, the host's 64-slot send queue ended 8,647 of 17,299 and the window 3: messages fell
  to 29 datagrams and the server still woke 14.4 thousand times a GiB. The window's room, which the row and the design
  doc blamed, is not the cut; both now say so.
- Doubled turn with 128 slots: 8,980 instants of 84 datagrams, 44 a message, server waits 8.0 to 8.9 thousand a GiB.
  128 slots alone change neither messages nor server waits (17,633; 16.2 thousand). Board (`quic_board.py
  --workload bytes`, 5 rounds, two interleaved runs), both ends MiB per CPU-second, HEAD against the arm: 1 MiB
  671/735 and 689/745, 64 KiB 674/725 and 672/733 (+8% to +10%); server waits 16 against 9 a MiB, ACKs 16
  against 9; wall 1,195/1,287, 1,180/1,282, 1,217/1,217, 1,144/1,250.
- As congestion interface version 10 (a fine host's turn: a quantum of whole datagrams up to two trains, the burst's
  cap in whole datagrams, 128 send slots): the 400-row grid moved two rows (1 Gbit/s, 100 us, 250 us turns, 512 KiB:
  drops 600 to 626 and 882 to 899, shares equal). The polled-host case failed: 500 us turns over 100 us with 1 MiB
  windows fell from 96% to 43% of 1 Gbit/s (2 reductions, 169 drops, then held to the initial window by the flight
  bound), and the 50 us host's second write to 285 MB/s (smoothed RTT 408 us against 148, over the 400 us idle).
  With a window the path holds (536 KB) the 500 us host passes. The board's client turned at 5.6 to 38.5 us over
  21 to 27 us minimum RTTs (3 of 4 runs at half of it or more; 4 of 4 at 75 to 86 us with two trains), so no gate on
  half the minimum RTT separates it from those hosts: the link that drains one train a turn does.

## Not landed

Version 10 (kept outside the tree for the next step): two trains a turn send twice what a 500 us host's link drains
a turn. It waits on the row's item "its turn burst held to what the path drains a turn", which caps the second train
by the path while the loopback board, whose path drains far more, keeps it. Landed: the cause corrected in
`turn_most`'s comment, the design doc and the row.

## Next

1. The turn burst held to what the path drains a turn, then version 10 on top, judged by the polled-host case, the
   grid, the board and a 20 ms netem row.
2. Why the 500 us host stays at 54 MB/s after two reductions: the flight bound holds it to the initial window.
3. CI: 47228154795's win-asan fine-wait figure, the first finished runs containing 1445af13, 550cdf96 and a431b572.
