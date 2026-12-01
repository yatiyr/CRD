# 2026-12-01: NET-PATH, a coarse host's slow-start window held to its flight, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [2026-11-25](2026-11-25-net-path-turn-regressions.md). User
decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC
(WSL2 linux-gcc-release, the scratch grid and a scratch two-flow case, both removed); no cloud machine.
**CI first:** nothing new to fix. 46737169363's one failure is the Vulkan SDK cut download e58dbfbd retries; the
other runs on c13b324b and 09fda510 have not started.

## Tried (engine unchanged at the end)

The window controllers grew on any round the pacer held, so a 1 ms host (1 Gbit/s, 20 ms, 512 KiB, NewReno) grew
17.8 MB over a 3.0 MB flight. Rule tried: a pacer hold counts for growth only while the burst is not held by the
train cap (`held_burst + datagram <= rate * turn`). Rows are link / drops / reductions, NewReno then CUBIC.

| 1 Gbit/s, 1 ms turn, 20 ms | HEAD | v1: gate per round | v2: gate per ACK frame | exact timers |
|---|---|---|---|---|
| 512 KiB | 91.4/164/4, 92.0/228/7 | 91.0/1469/2, 91.2/1511/4 | 79.9/769/2, 91.3/792/4 | 72.6/2792/2, 95.8/3946/3 |
| 256 KiB | 88.0/234/3, 90.9/291/6 | 86.3/1317/1, 87.8/1337/2 | 68.0/126/1, 84.3/129/2 | 65.1/2439/2, 85.3/3584/3 |

- v1: the window stays within reach of the flight, so the train cap's untaught doubling (97,200 to 194,400 bytes)
  passes its one-train depth probe and its drain round then sends 1.55 times the link for a whole round: 1,376 drops
  in one episode, which teach the cap and start no congestion event.
- v2: the window tracks the flight, and a reduction now halves the rate, so NewReno recovers as Reno does (above
  exact timers' 72.6 and 65.1). The 100 Mbit/s 16.7 ms rows held (96.2 and 94.0 against 96.5 and 94.0), as did the
  500 us host over 50 us (99.97%) and 64 KiB (51.7%).
- HEAD's higher rows are not an aggressive host. A 1 ms host and an exact-timer host of the same controller sharing
  1 Gbit/s for 20 s (scratch `run_flows`; 2 and 20 ms; 256 and 512 KiB): the 1 ms host takes 17.5-23.9% on HEAD and
  14.0-22.0% on v2. The train cap, which a competitor's queue teaches down, starves it.
- Not landed: v2 regresses CUBIC at 256 KiB by 6.6 points and raises drops 3.5 to 4.7 times at 512 KiB, against
  the never-regress rule. The diff is kept outside the tree.

## Next

1. A coarse host's fair share: judge the cap's drain round by the bytes acknowledged per turn, not by loss alone, so
   a probe past what the path drains a turn fails before the queue overflows. Then a loss in a competitor's queue
   need not teach the cap below the host's share. Then v2's window rule. Gate: the two-flow share, and the grid
   showing no row below HEAD.
2. BBR's burst bounded by a loss-taught train cap (the 2026-11-25 Next 2).
