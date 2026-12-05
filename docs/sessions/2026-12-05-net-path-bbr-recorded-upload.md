# 2026-12-05: NET-PATH, a relay row's upload recorded and replayed: BBR's Startup overshoot is ACK aggregation

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), rotation batch (BBR, one in three; follows
[the two-way fixture](2026-12-02-net-path-two-way-fixture.md)). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and win-debug; no cloud machine. **CI:** nothing to
fix: 47493660669 has no failed job (win-asan 2/2 running); 47504541308 (cd3006d0) is pending.

**Landed (tests and tools; the engine and BBR's storage bound are unchanged).**
- `crd-quic-peer --sent-packets N` and `quic_interop.py --sent-packets N` lift BBR's defaulted bound without a scratch
  build; `--record FILE` writes one bottleneck case's datagrams toward Cerid (`Relay.arrivals`, kept or dropped) as a
  C++ include naming the failed check. Pinned: `bbr_relay_upload.inc`, the ngtcp2 Reno client row at 65,536 packets,
  failed on a 39.3 ms mean queue with 31 drops toward the client (the replay cannot read that queue).
- `Flow::set_recorded` replays it open loop. The new case, receive times off and on: every byte enters, the upload
  drops 25 (the run: 27), 31.7% of the server's ACK frames come within 50 us of the one before (real rows: 19-29%),
  the echo completes, and a rate floor: Startup ends at 95% of the link or above, the echo is done within 2.1 s.
  Teeth: a replay at twice the recorded speed fails 4 checks in each mode. A return link under one ACK: 16 of 16 ACKs
  dropped, every packet acknowledged by the probe timeout's ACK, none lost.
- At 65,536 packets the 10 relay rows passed 9, 7 and 7 of 10; every failure was an ngtcp2-client row.
- `[bbr]` passes on linux-gcc-release, linux-gcc-debug and win-debug (34 and 35 server drops on each), all 383
  `[net-path]` cases on release, CTest's 19 guards, all 180 `crd-net-quic-interop-ngtcp2` rows once, and clang-tidy.

**Cause, on the replay (HEAD).** Startup's flight peaks at 292.8 KB (receive times off) and 285.6 KB (on) against
the 225 KB the path holds, 34 and 35 drops. The window steps from 182 to 252 KB at 491 ms at a 2.25 MB/s reading, under
the link; 2 x BDP is 135 KB, so `extra_acked` is about 117 KB (derived, not traced). The 2.83 MB/s over-read follows
the drops, and receive times leave the overshoot, so the fix is no receive-time gate.

**Arms, none landed** (`~/cerid-track-c-build/arms/2026-12-05-bbr-startup-*.diff` in WSL):
- no aggregation allowance until full bandwidth (Linux BBRv1): 0 drops and real rows 50 of 50, but Startup ends at
  1.0 MB/s, the echo at 2.70 s against 2.04, and the 25/60 return-queue shape reads 91.95% against its 94%;
- the aggregation epoch restarted each Startup round: 271.2 KB, 35 drops;
- Startup's allowance capped at one BDP: 247.2 KB, 42 drops, the 25/60 shape 93.8%.

## Next

1. CI: 47493660669's win-asan 2/2; 47504541308 and this push (MSVC, ARM64, ASan, TSan; win-tidy on test_bbr.cpp);
   the ring case on TSan; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve.
2. Bulk gap (two batches): the byte-paced step once the 1 MiB rows, the 60 Hz rows and the multipath case hold, with
   its unit cases and `fuzz_quic_stream`; then the written rule's asking row, `lowered >= 2`, SCReAM and the held
   writer's premise. Rotation after: the startup chain's item 4.
3. BBR (one in three): a Startup at or under 225 KB on the replay with its rate floor and the 25/60 shape at 94%;
   then the real rows 5 of 5 behind both clients (mean queue included), 180 interop rows twice, the bound lifted.
4. Carried: the client's system time per call; the unbounded shape; a second 1 MiB run; the lossy netem and split
   rows; the 200 ms row's 60 asks and the room arm; the jittered-host gap; SCReAM's seed 2; the `WSAPoll` tail; timer
   cost and wake latency; the tail drop's undo; ACK_FREQUENCY on by default; macOS waits; a coarse host's fair share;
   single-datagram loss.
