# 2026-12-04: NET-PATH, Prague's burst covers a coarse host's turn (congestion interface version 10)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the held-branches note](2026-12-04-net-path-held-branches.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here.
**CI:** nothing to fix (47265327955's win-debug and 47262679732's asan shard 1 still run; 47305814979 pending).

## What landed

- Version 10: Prague measures the host's turn (`host_turn_ns`, so the path's coarse-host and half-RTT rules read it).
  On a turn of a send quantum or more it bursts a held flight's turn as the window controllers do (`turn_burst`,
  within the loss-taught train cap, `trains()`), its floor its own 250 us burst within the proven train; a finer host
  keeps 250 us, and its rounds forget the cap (`forget_trains`): a probe its 250 us bursts marked before the turn was
  measured held every later 60 Hz frame to the initial window (0.86 MB/s).
- The floor: the window controllers' initial window put 10 datagrams a turn into `picoquic_interop.py`'s 1 ms step at
  2.5 MB/s (9 of 50 cases failed, links at 6% to 12%); an own burst past the proven train made every train a probe,
  and its losses (millions in 5 s) started no congestion event. Within the proven train, both are gone.
- Section 2.5.2 has no BCP 14 keyword: a burst induces at most MAX_BURST_DELAY of queue. A host sending once a turn
  queues a turn's bytes at any rate that fills the link, so 250 us there only sent less.

## Evidence (WSL2 release; `Flow`, 5 s, 1 ms each way, 1 ms turns unless named)

| Row | Version 9: share, drops | Version 10 | NewReno 10 |
|---|---|---|---|
| 1 Gbit/s; 12 KB / 32 KiB / 256 KiB | 6.4%, 25 / 18.6%, 26 / 66.5%, 398 | 9.6%, 17 / 25.8%, 20 / 97.1%, 600 | 9.6%, 10 / 25.8%, 20 / 92.3%, 606 |
| 100 Mbit/s; 12 KB / 128 KiB | 63.9%, 25 / 99.8%, 58 | 95.8%, 17 / 99.6%, 185 | 95.9%, 10 / 99.9%, 179 |
| 100 Mbit/s 512 KiB, 60 Hz | 34.5%, 58 | 92.5%, 888 | 92.9%, 888 |
| 1 ms L4S step, 1 Gbit/s / 100 Mbit/s (peak queue) | 45.5% (242 KB) / 89.5% (29.7 KB) | 98.2% (165 KB) / 99.5% (22.8 KB) | - |

- Exact and 250 us hosts: version 10 equals 9 in bytes, drops, marks, peak queue, reductions; release quantum 0.
- Connection: 1 ms stream backlog 111.1 MB/s (68.6); 60 Hz 11.9 MB/s (0.94), served at frames and 5% jitter alike;
  500 us over 100 us 120.4 (28.6), as the path's half-RTT rule now reads Prague's turn; a fixed 774 KB window on 1 ms
  turns 111.0 (111.3), where NewReno and CUBIC move 105.3 and the initial-window floor had held Prague to 105.0.
- New Remaining items: that 105.3 of NewReno and CUBIC; a 1 ms host with 5% jitter measures 967 to 997 us, under a
  quantum, and keeps one train (CUBIC 62.6, Prague 77.2 MB/s).
- Teeth: Prague's turns off at version 10 fails 23 checks; an uncapped turn burst dropped 130 against NewReno's 10 at
  12 KB; without `forget_trains` 60 Hz moves 0.86 MB/s. The queued-datagram branch still fails only on Prague 9's arm.
- Fuzz: the old oracle (no Prague train cap) failed in 50 runs; that input joins `corpus-congestion`. Seed 1 ran
  1,132,212 runs clean (600 s). Seed 2 failed after about 720,000 on the dry-flow oracle (NewReno, window 149,029
  against 147,072), equally on 0ab8434b's engine: a defect of the dry rule, not of this change (Next 1).
- Debug: 1,284 cases (1,276 pass, 8 skipped), 11 `[.netns]` and 19 guards pass; `picoquic_interop.py` 50 cases pass
  (152 s); `crd-fuzz-net-quic-connection` 16,581 runs (360 s, seed 3) clean.

## Next

1. The dry-flow fuzz red (`build/track-c-scratch/crash-f82440754523774b8176e071f99aa155d22a24c3`): its cause, the
   fix, the input into `corpus-congestion`.
2. NewReno's and CUBIC's 105.3 MB/s on the fixed-window row (Prague 111.0) and the jittered 1 ms host (967 us).
3. Carried: the lossless gap (103 against 112 MiB/s) and its window cuts; the slow-start window under a pacing-limited
   flight with data waiting; the dry reading, the two-trains change (now version 11) and the drain trace; CI reads.
