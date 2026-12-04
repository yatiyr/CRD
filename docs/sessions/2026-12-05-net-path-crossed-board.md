# 2026-12-05: NET-PATH, the server's sleeps read and the board's crossed pairs

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release); no cloud machine. **CI:**
nothing to fix: 47436293543 (b4bf4bf6) has no failed job, 17 still running; 47441363613 (b9299696) pending.

## The sleeps are idle time, not the ring

Server sleeps (`ru_nvcsw`) a GiB, single shimmed 1 GiB runs at 64 KiB windows: before the ring change 5,981 and
4,174, with it 6,238 and 6,753, ring off 6,851 and 7,421, msquic 3,519 and 3,314. Seven interleaved rounds: ring on
633 ms a GiB at the server, off 635, so the ring stays, and neither the last note's "ring off under msquic" nor its
"sleeps rose with the ring" reproduced. The wait lengths (a shim bucketing each `ppoll`) are 10 to 100 us: a faster
server waits on a saturated client (733 ms of CPU a GiB at 721 ms of wall) in pieces of 20 to 30 us. The blast board
(`[.udp-board]`, three rounds twice) keeps the ring's advantage after `COOP_TASKRUN`: 330 to 370 thousand of 400
thousand datagrams received against 342 to 379 thousand with interrupts and 305 to 330 thousand by `recvmmsg`.

## Crossed pairs (two five-round runs, one connection, 64 KiB, client/server ms a GiB)

| pair | client | server | server sleeps a GiB |
|---|---|---|---|
| crd-net both | 733, 790 | 592, 631 | 5,943, 6,598 |
| crd-net, its server never sleeping (spin arm) | 697, 730 | 718, 748 | 0 |
| msquic both | 703, 700 | 620, 585 | 3,007, 3,451 |
| msquic server, crd-net client | 712, 711 | 663, 644 | 2,817, 2,727 |
| crd-net server, msquic client | 774, 797 | 629, 608 | 4,974, 6,411 |

Both ends summed, neither swap closes the gap: 1,355 and 1,365 ms a GiB (msquic server), 1,403 and 1,407 (crd-net
server), against crd-net's 1,325 and 1,419 and msquic's 1,325 and 1,285; one end's share moves with its peer (msquic's
server 663 and 644 with crd-net's client, 620 and 585 with its own). A crd-net server costs crd-net's client 21 and 79
ms a GiB more than msquic's server does, msquic's client 71 and 97; a never-sleeping server removes 36 and 60. The
client's `sendmmsg` takes 162 to 164 ms a GiB against a sleeping crd-net server, 108 to 113 against the spinning one and
131 to 132 against msquic's: the sender pays each wake. Its turns end mid-train: 23.0 to 23.3 thousand messages a GiB,
53% full (45 or 46 datagrams), against msquic's 18.9 thousand, 83% full. A crd-net server acknowledges msquic's client
15 to 16 times a MiB (msquic's server: 9 to 10).

## Landed: `quic_board.py --cross` and sleeps per MiB

Two arms pair each server with the other's client, each end run and checked as its own program (`Arm.end`, `Arm.own`:
the loop and trim tables keep crd-net pairs); the bulk table reads each end's sleeps per MiB. The CTest
`crd-net-quic-board-check` runs the crossed pairs over every workload (passes, linux-gcc-release). Unit tests: five
cases (19 pass); teeth: `own()` as the offload alone fails two, the group read from the arm fails one. Board, five
rounds, best (median) MiB per CPU-second: 64 KiB crd-net 757 (738), msquic 820 (810, 1.08), crossed 781 (780) and 777
(750); 1 MiB 756 (750), 807 (785, 1.07), crossed 770 (757, 1.02) and 744 (736, 0.98); server sleeps a MiB 6.3, 4.4,
3.2, 5.5.

## Next

1. CI: 47436293543's running jobs (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather,
   the ring case on Linux and TSan, the turn case's time on win-public-checks); win-debug-scalar's DX12 curve case;
   `crd-net-quic-board-check`'s five arms on the debug and sanitizer lanes against its 300 s timeout (8.7 s here).
2. Bulk gap, batch two: count why each client turn ends (pacer release, window, flow control, queue) and take whole
   trains a turn with the simulator grid; the server's ACKs to msquic's client; the board in both arm orders; the blast
   board with trains (GRO printed); the client's 33 to 48 ms outside its calls.
3. Rotation after it: the 60 Hz 256 KiB rows' window under one frame after a halving (judged at 60 s); version 12
   again with the shrinking-queue case and the loopback board; the drain rule's 60 Hz collapse and its owed tests (a
   `Flow` pair, the sampler edges, the 50 us oracle with a red arm), the version 11 pin beside version 12's; the hold's
   two preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows, the ring's blast loss with
   trains.
