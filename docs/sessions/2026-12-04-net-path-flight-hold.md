# 2026-12-04: NET-PATH, slow start held to twice the flight, measured and not landed; owed retirements in a byte

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the HyStart split](2026-12-04-net-path-hystart-split.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release, -debug, linux-clang-fuzz); no cloud machine. **CI:** nothing to fix: 47342913403 (5ce9fdf1)
has no failed job with 13 still running, and 47368442168 is pending. The arm is kept outside the tree
(`~/cerid-track-c-build/arms/2026-12-04-slow-start-flight-hold.diff`, narrowed; the unnarrowed `congestion.cpp` beside
it). Its fuzz oracle does not follow the narrowing and never ran.

## The arm (congestion interface version 12, the flight-hold arm)

Slow start grows only below twice the largest flight of the round or the last (Linux's `tcp_is_cwnd_limited`), the
flight carried through a live swap and cleared by a Retry. One binary ran version 11 and 12 (`CRD_V`); its version 11
grid matches HEAD's binary on all 400 NewReno and CUBIC rows (HEAD's grid has no Prague).
- Alone, it holds a 60 Hz host to 0.86 MB/s (6.9% of 100 Mbit/s): a coarse turn's burst is a millisecond of its rate
  while the turn's bytes are under a train, so each frame sent the initial window (traced: a 58,880-byte window over
  a 29,440-byte flight at a 33 ms smoothed RTT; a turn passes a train near a 104 KB window, 3.5 flights). Revision:
  such a turn bursts its whole datagrams. The executor case's 60 Hz rows then equal version 11; the grid's 60 Hz rows
  move -5.8 to +9.3 points.
- Prague's exact 1 ms row at 100 Mbit/s: first slow-start drops 177 to 89 (NewReno 90 to 86). Narrowed to turns
  coarse at the rate (so the window still finds a sub-millisecond turn coarse): 115, and the committed 64 KiB at
  500 us case back to 32.8 MB/s (27.0 unnarrowed).
- Grid, 600 rows of 10 s: drops in the held columns fall 10% to 19% (1 ms turns: NewReno 16,135 to 14,123, CUBIC
  19,603 to 16,041, Prague 14,407 to 12,675), but rows lose share: 1 Gbit/s, 1 ms turns, 512 KiB, NewReno 20 ms
  92.6% to 62.6% (exact-timer NewReno there 51.9%), Prague 10 ms 89.2% to 67.5% (exact-timer Prague 96.5%), CUBIC
  60 Hz 0.1 ms 256 KiB -5.8 points, Prague 1 Gbit/s 2 ms 1 ms turns -6 to -8, and Prague's exact 1 ms row at
  1 Gbit/s drops 30 to 128. Not landed: it lands once every coarse row holds version 11 within 0.1 point, or the
  operator accepts named rows as artefacts.
- HyStart's oracle, unnarrowed: Prague still drops at 61 ms, before its conservative phase at 62 ms; NewReno enters
  it at 39 ms and still drops 86 at 87 ms. It fails on HEAD, so it is not a committed test; the jittered gate keeps
  its `!= 0` check (NewReno 93 to 90).
- Why the deep rows fall, traced: both versions send the same flights and drop the same 903 datagrams to the first
  reduction. There the train cap, 124,800 bytes a 1 ms turn (the link's rate, down from 259,200 and 141,600 with the
  losses), sets the rate in both: version 11's window was 40.7 MB over a 6.27 MB flight and 21.0 MB after halving, so
  its loss answer is the cap's; the arm's 12.3 MB halves to 6.27 MB, a second loss at 1.74 s (flight 5.57 MB over the
  path's 5.5 MB) halves it to 3.14 MB under the cap, and avoidance regains a datagram a 43 ms round. Which of the two
  should govern a coarse host's rate after a loss is the open question.

## Landed: owed retirements in a byte

`QuicCidSpace::m_owed` is a `u8` beside the space's two flags (a static assertion keeps 16 entries in it), 8 bytes
less a space. Debug `[cids],[quic-connection]` pass (225 cases); the CID and connection corpora replay; libFuzzer
120 s on the CID target, 274,679 runs, clean; the 19 guards pass.

## Next

1. CI: 47342913403 (with win-debug `diag10c`), then the first finished run holding 6706bc9c to this batch, and the
   stream fuzzer's MSVC build there.
2. The bulk gap first (five batches went to coarse-host slow start): the slot predicates (`path_open` 1.3%,
   `data_path` 13 calls a datagram), pacing 3.8%, the server's wakes.
3. The slow-start hold's two preconditions, now Remaining: a coarse turn bursts its whole datagrams under a train,
   and whether the train cap or the window answers a coarse host's loss. Then the hold, the drain rule and the
   Prague sub-millisecond arm (its line-635 exemption, swap case and fuzz assertion).
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
