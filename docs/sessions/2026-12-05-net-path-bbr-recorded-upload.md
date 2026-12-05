# 2026-12-05: NET-PATH, a relay row's upload recorded and replayed: BBR's Startup overshoot is ACK aggregation

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), rotation batch (BBR, one in three; the last BBR batch was
[2026-12-02](2026-12-02-net-path-two-way-fixture.md)). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and linux-gcc-public-checks; no cloud
machine. **CI:** nothing to fix: 47493660669 has no failed job (win-asan 2/2 still running); 47504541308 (cd3006d0,
the first holding 1acc2e99 and bbf7b95e) is pending.

**Landed (tests and tools; the engine is unchanged).**
- `crd-quic-peer --sent-packets N` and `quic_interop.py --sent-packets N`: a run lifts BBR's defaulted storage bound
  without a scratch build. `--record FILE` runs one bottleneck case and writes each full datagram that reached the
  bottleneck toward Cerid (`Relay.arrivals`, kept or dropped) as a C++ include, with the failed check in its header.
- `Flow::set_recorded` (bottleneck_fixture.hpp): an open-loop source that enters each recorded datagram at its time
  and size; the far end still acknowledges and echoes. `tests/foundation/net/bbr_relay_upload.inc`: the ngtcp2 Reno
  client row, `--sent-packets 65536`, which failed on a 39.3 ms mean queue (31 drops toward the client).
- Case "BBR: a relay row's recorded upload, replayed ...", receive times off and on: every recorded byte enters, the
  upload drops 25 (the run: 27), 31.7% of the server's ACK frames come within 50 us of the one before (real rows: 19%
  to 29%), the echo completes, the server drops under 1%, and a rate floor (Startup ends at 95% of the link or above,
  the echo is done within 2.1 s). Teeth: a replay at twice the recorded speed fails 4 checks in both modes.
- The two-way case gains a return link under one ACK: all 16 ACKs dropped, every packet acknowledged by the probe
  timeout's ACK (round trip over 2 x 15 + 25 ms), none lost.
- Reproduced first: at 65,536 packets the 10 relay rows passed 9, 7 and 7 of 10, all failures ngtcp2-client rows.

**Cause, measured on the replay (HEAD).** Startup's flight peaks at 292.8 KB with receive times off and 285.6 KB
with them on, against the 225 KB the path holds; 34 and 35 drops. The window steps from 182 to 252 KB at 491 ms while
the bandwidth reads 2.25 MB/s, under the link: 2 x BDP is 135 KB, so `extra_acked` is about 117 KB. The over-read
(2.83 MB/s) comes only once the drops have started, and receive times leave the overshoot. The fix is therefore not
a receive-time gate; the row's earlier "bounds what an over-reading does" is corrected.

**Arms tried, none landed** (diffs outside the tree):
- A, no aggregation allowance until full bandwidth (Linux BBRv1's `bbr_ack_aggregation_cwnd`): 0 drops, real rows
  50 of 50 in 5 runs, but Startup ends at 1.0 MB/s at 491 ms, the echo finishes at 2.70 s against 2.04, and the
  return-queue 25/60 shape reads 91.95% of the link against its 94% check.
- B, the aggregation epoch restarted each Startup round: 271.2 KB, 35 drops.
- A2, Startup's allowance capped at one BDP: 247.2 KB, 42 drops; the 25/60 shape 93.8%.

## Next

1. CI: 47493660669's win-asan 2/2; 47504541308 (MSVC, ARM64, ASan, TSan on 1acc2e99 and bbf7b95e); the ring case on
   TSan; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve.
2. Bulk gap (two batches), then rotation: the startup chain's item 4.
3. BBR (one in three): a Startup that keeps the replay at or under 225 KB with the case's rate floor and the 25/60
   shape at 94%, then the real rows 5 of 5 behind both clients, 180 interop rows twice, and the bound lifted.
4. Carried from the [window-step note](2026-12-05-net-path-window-step-pace.md): the byte-paced step and its unit
   cases; the written rule's asking row, `lowered >= 2`, SCReAM and the held writer's premise; the client's system
   time per call; the unbounded shape; a second 1 MiB run; the lossy netem and split rows; the 200 ms row's 60 asks
   and the room arm; the jittered-host gap; SCReAM's seed 2; the `WSAPoll` tail; timer cost and wake latency; the
   tail drop's undo; ACK_FREQUENCY on by default; macOS waits; a coarse host's fair share; single-datagram loss.
