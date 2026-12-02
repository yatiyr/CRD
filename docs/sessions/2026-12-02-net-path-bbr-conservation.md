# 2026-12-02: NET-PATH, BBR packet conservation tried against the relay rows (not landed)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows [the receive interval](2026-12-02-net-path-receive-interval.md).
All runs on this PC (WSL2 linux-gcc-debug, linux-gcc-public-checks); the engine is unchanged. **CI first:** nothing
to fix; 46824516077 (b9108935) is still running with no failed job, and 46831603190 (8b5c182c) is pending.

## The fixture on the relay row's 4 MiB transfer (receive times off, as no interop peer sends them)

Drops over the 3,495 datagrams that reached the link, as quic_interop.py counts them: the 50/100 ms return queue
59 (1.69%, from 422 ms), the 300/1700 ms queue 22 (0.63%), the 25/60 and 100/700 queues and no return queue 0.
With receive times on: 5 and 24. The 59 split: 12 at 422-424 ms, before any loss is seen (Startup's window 244.8 KB
at a 3.24 MB/s reading, the path holding 225 KB), and 47 at 512-520 ms, after it, while the window stayed 286.8 KB
in recovery and every lost packet's room went to a new one.

## Tried: packet conservation (Linux BBR's `bbr_set_cwnd_to_recover_or_restore`; draft-07 has none)

- On every loss (the first frame of a recovery period cuts the window to the flight plus what it acknowledged, later
  frames keep at least that, each lost packet's bytes leave the window, recovery's end restores the saved window):
  `[bbr]`'s 1% random-loss case fell from 82% of the link to 73.8%, under its 75% bound.
- Only in a recovery period whose losses passed BBR.LossThresh (2% of the lost packet's in-flight): the fixture's
  59 drops became 19 (0.54%), the 300/1700 shape's 22 became 15; crd-net-tests 1,220 pass, 8 skip.
- The 20 `--only "cerid bbr"` interop rows, 5 runs each, BBR's storage lifted to 65,536 in a scratch build:
  with it 95 of 100 (drops 42 to 61 of 3,352 to 3,560 datagrams, 1.18-1.79%, every one an ngtcp2-client row
  toward the client; two 30.5 and 30.7 ms mean queues); HEAD 96 of 100 (37 to 82 drops, 1.16-2.14%, the same rows).
- Not landed: the real rows did not move, and its random-loss, shallow-buffer, fuzz and 128-packet costs were not
  measured.

## Finding

The relay rows' excess comes before any loss is seen. The startup-overshoot trace
([2026-12-02](2026-12-02-net-path-bbr-startup-overshoot.md)) had Startup's window at 306 KB: 2 x 97 KB at a 3.08 MB/s
reading plus 112 KB of `extra_acked`. The fixture's peak is 244.8 KB with about 47 KB of `extra_acked`: its return
queue, one shape ahead of every ACK, does not reproduce the aggregation that ACKs riding behind the peer's echo data
in the same 150 KB queue give. Total drops are therefore no oracle for the fix; Startup's peak flight against the
rate times the round trip plus the buffer, or the drops before the first detected loss, are.

## Next

1. A bidirectional fixture: ACKs enter the other direction's link behind an echo flow's data (a far-end arrival
   event ordered with the sends; with no return link set the event order stays as it is, held by the congestion,
   Prague, GCC, SCReAM and coupled suites unchanged), failing on HEAD by Startup's peak flight with receive times off.
2. Then the bound on what `extra_acked` adds in Startup, held to the real rows (5 of 5 behind both clients).
