# 2026-12-05: NET-PATH, a coarse host's share of a shared bottleneck is drop-tail's cost to its burst

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other-item turn: a coarse host's fair share (no batch
since [2026-12-02](2026-12-02-net-path-turn-drain-read.md)). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and -debug; no cloud machine.
**CI:** nothing to fix: 47510340585 and 47514834890 have no failed job (5 and 20 still running).

**Measured** (`run_flows`, 1 Gbit/s, 256 and 512 KiB drop-tail, NewReno and CUBIC; 20 s at 1 ms each way, 120 s at
10 ms; share of the first flow, %; the scratch diff with clause and binding counters is kept outside the tree):

| arm | 1 ms each way | 10 ms each way |
| --- | --- | --- |
| 1 ms host beside an exact host (HEAD) | 16.8-23.9 | 14.5-27.9 |
| the same, cap ignored and `teach_train` off (every loss a congestion event) | 17.9-24.3 | 17.2-30.5 |
| two exact hosts | 43.6-51.7 | 44.7-55.5 |
| version 7 1 ms host beside an exact host | 9.6 | 9.7-11.6 |
| two 1 ms hosts half a turn apart (HEAD; plain control) | 49.6-51.0; 49.1-50.9 | 45.5-54.1; 48.6-50.3 |
| two 1 ms hosts on one turn, the first sent first (HEAD; plain) | 98.4-98.9; 86.8-88.8 | 95.5-99.4; 85.6-92.6 |

- Not an artefact: list order, start offsets of 0.37 and 0.78 ms and a 0.5 ms turn phase move the mixed row by at most
  4 points (10 ms rows 5.4). HEAD's one-turn and half-phase pairs at 10 ms ran 20 s.
- Cause: the plain control takes the same share, so no train-cap rule moves it (the 2026-12-01 note's "the cap
  starves it" is corrected). The exact host keeps the queue full and drop-tail drops the 1 ms burst's tail: at 1 ms
  and 256 KiB the coarse host reduces 104 to 132 times against 29 to 35 in 20 s, with either rule.
- One turn, two connections (one event loop sending them in a fixed order): HEAD's leader never reduces, as every loss
  of its reads as a train probe's (0 to 5 probe, 5 to 9 drained, 38 to 215 inside a taught period) and the other
  reduces 97 to 937 times; with every loss a congestion event the leader still takes 86 to 93%.

**Landed:** `Flow::set_turn(period, phase)` (another host's timer phase; at phase 0 the same instants, full `[net]`
release 1086 cases pass) and the case "a host on a 1 ms timer shares a drop-tail bottleneck evenly with another half
a turn apart, and beside an exact-timer host keeps at least version 7's share" (thousandths at 10 s: exact pair 509
and 531, half-phase pair 499 and 504, mixed 194 and 186, version 7 95; 3.2 s on debug).

**Remedies, unmeasured:** a coarse host's turn leaving paced by the kernel (Linux `SO_TXTIME` with the fq qdisc's
departure times; Windows has no per-datagram send time), and a host interleaving the trains of the connections due in
one turn instead of sending each whole in a fixed order (whether `QuicHost` does is the first read). The one-turn
leader's zero reductions are an oracle for the drain-excuse discriminator.

## Next

1. CI: 47510340585's 5 running jobs; scheduled 47514834890 (TSan ring, public-checks board time, win-debug-scalar
   DX12); the first run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 and this case (MSVC, ARM64, ASan,
   TSan, win-tidy).
2. Bulk gap (next two batches): the [drain-excuse note](2026-12-05-net-path-drain-excuse.md)'s Next 3, with the
   one-turn leader's zero reductions added to its oracle.
3. Rotation after: the startup chain (the turn-drain chain's items in the flight-in-use note's Next 3); then the
   share's remedies (the host's train order within a turn first, then paced sends), BBR (one in three, a new oracle),
   ACK_FREQUENCY on by default, macOS waits.
4. Carried: the jittered-host gap; the dark path's 1.43 s to clear; the client's system time per call; the unbounded
   shape; a second 1 MiB run; lossy netem and split rows; the 200 ms row's asks and room arm; SCReAM's seed 2; the
   `WSAPoll` tail; timer cost and wake latency; the tail drop's undo; single-datagram loss.
