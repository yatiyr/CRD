# 2026-12-05: NET-PATH, version 13 on a same-binary pair: the layout floor at 64 KiB, a real cost at 1 MiB

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the startup chain's follow-up (the
[turn-drain note](2026-12-05-net-path-turn-drain-v13.md)'s item 2). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to
fix: 47548015040 (25c695d6, the first run holding 1f488206 onward) has no failed job and 11 still running.

**Landed (03f71ca0):** `crd-quic-board --congestion-version N` (refused past the build's or where
`congestion_policy_valid` refuses it: 0 and 14 exit 2) and `quic_board.py --cerid-version/--baseline-version`; without
`--baseline` the baseline arm is `--cerid`'s own program, so one binary's two versions pair with no build or layout
between them. Two new unit cases (`test_quic_board.py`, 24 cases); `crd-net-quic-board-check` passed.

**Version 13 against 12 in one binary** (MiB per CPU-second both ends, best of 5 rounds; slot order swapped):
- 64 KiB loopback: 412/405, 406/399, 426/418, 441/438 (13 first): +0.7 to +1.9%. Netem 4 MiB (10 rounds):
  106/103, 107/107, 103/103. The earlier 5-10% fall was the two-binary layout floor (`base-v12` against this binary
  at 12: 407/404).
- 1 MiB loopback (10 rounds): 680/691 and 693/734 (-1.6%, -5.6%; medians -3.0%, -3.6%) against a 12/12 spread of
  0.3% and 2.3%; datagrams a send message 33.8 and 35.0 against 35.6 and 36.8 (12/12: 36.2 to 37.9). Real.
- Cause (a scratch print, removed): the lesson fires 124 to 220 times a GiB on loopback at 1 and 4 MiB windows (none at
  64 KiB), on host turns of 35 to 243 us, each time a datagram past the drain; heads stand 1.6 to 31 half turns over the
  base and the queue's change over the eight instants is centred on 0 (the simulator's rows: exactly 2 half turns, no
  change). Reductions are equal under both versions, so the lesson buys nothing there.

**Two fixes tried, both held:** (1) the drain as the instants' rate times the host's turn instead of their mean kept
the loopback lessons (140 to 194 a GiB: the ACK gap is about a turn there) and failed the executor case; (2) a gate to
turns of half a send quantum or more made loopback level (four pairs within the 12/12 spread, equal datagrams a send),
but the jittered 1 ms row lost its lesson again: 16 drops and 1 reduction against 0, the rate gate's signature. Version
13 stays held; the rebased arm is
`~/cerid-track-c-build/arms/2026-12-05-v13-half-quantum-gate-and-harness-on-03f71ca0.diff`.
One netem run's version 12 arm failed `Link.check` (5,973 datagrams in 5,972 messages, `x3-4m-b2.log`).

## Next

1. CI: 47548015040's last jobs (MSVC, ARM64, ASan, TSan, tidy; the SCReAM/GCC handover time).
2. This chain: why the jittered 1 ms row's first slow start needs a lesson while its turn reads under half a quantum (a
   trace of its turn and drain before the first reduction); then a loopback-safe lesson; version 12's mislabel stays.
3. Bulk gap (two batches): the written-ACK arm's four reds; a lost-report case only the ride repairs; the flag deleted;
   the fuzz build; the shimmed run's `Link.check` (now also on netem: the coalesced pair above); the split link's 0 to 2
   reductions; 64 KiB server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`,
   PMTU one-end 1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT; the asking row.
4. Rotation, other item: ACK_FREQUENCY on by default (CUBIC's LEO data, Prague trajectory 0, explicit off,
   `ack_every`, `--ack-frequency` round, the CPU clause, the split link's 262 against 19 ACK datagrams a MiB); then
   share remedies, BBR (one in three), Windows and macOS waits.
5. This chain, carried: the fixture's in-phase tie; the window left above the cap's flight (RFC 9002 7.8, the 2196
   `Flow` row); 750 us over 20 ms keeps 0 reductions on 876 drops; the jittered 1 ms estimator; the 500 us jittered row;
   why a cap one datagram short halves 60 Hz; 750 us 119.33.
