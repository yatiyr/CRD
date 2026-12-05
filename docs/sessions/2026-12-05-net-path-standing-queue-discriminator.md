# 2026-12-05: NET-PATH, a standing-queue test on the drain excuse, and the 20 ms row's 85% traced to an unused window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two, item 3 of the
[drain-excuse note](2026-12-05-net-path-drain-excuse.md). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47510340585 and 47514834890 have no failed job (both still running); 47523717902 cancelled.

**Discriminator** (a train-probe loss is excused only while the last round's minimum RTT less the minimum is under
the train's bytes at the round's delivered rate). Printed first: on the 1 ms rows it denies the step's 1094, 1185
and 1197 ms excuses (standing 1.9 to 3.1 ms against 1.0 to 1.2 ms) and keeps 1113 (0.99 against 1.56); at 60 Hz it
denies 2054 and 2904 ms (47.9 against 16.7 to 19.8 ms). It does not separate the served 60 Hz rows: their RTT comes
in whole turns (minimum 33.3 ms), so 2100 ms reads 16.67 against 16.71 ms; less a turn, it excuses everything.

**Arms at version 12** (gated; version 11 and below unchanged; the bump alone passes all 1086 `[net]` cases).
Executor case, MB/s / drops / reductions:

| row | HEAD | discriminator | + flight-in-use cut |
| --- | --- | --- | --- |
| 1 ms 1 MiB exact (NewReno, CUBIC) | 119.7/128/0 | 120.2/171/2 | 119.7/128/1, 119.8/128/1 |
| 1 ms 1 MiB jittered | 118.8/53/0 | 118.8/53/0 | 118.8/53/0 |
| 60 Hz exact, served, served jittered: drops | 218, 213, 172 | 102, 213, 172 | 8, 103, 97 |
| 500 us, 500 us jittered, 750 us, 50 us 10G: drops | 309, 239, 544, 298 | 252, 239, 334, 298 | 164, 165, 191, 151 |
| 60 Hz Prague: drops | 169 | 95 | 4 |

The discriminator alone passes every `[net]` case but adds 43 drops and 2 reductions on the 1 ms rows: held. With
the cut, drops fall on nine rows and rates stay within 0.2 of HEAD except served jittered (11.8 against 12.0) and
500 us (120.1 against 123.1, the second half's rate; the whole transfer takes as long, flight-in-use note); 28
assertions fail in 12 cases. Adding the byte-paced step: jittered 1 MiB 120.4/46/1, served rows 220 drops each.

**The 20 ms row's 85%** (1 Gbit/s, 256 KiB, `Flow`, 10 s): HEAD's 1 ms host reads 88.0 (NewReno) and 90.9 (CUBIC),
but an exact-timer host on the same row reads 65.0 and 85.3 under either version, with 2439 and 3584 drops. With the
cut the 1 ms host reads 65.3 and 84.6 with 194 and 196 drops. So version 11's lead is a reduction taken from a window
the pacer held above the flight: RFC 5681's FlightSize and RFC 9438 section 4.6 say to cut the flight. The same holds
at 250 us over 20 ms (93.7 to 63.6 NewReno against the exact host's 58.5). One gap is real: 250 us, 32 KiB, 2 ms
(74.8 and 85.3 against the exact host's 82.6 and 92.9, where HEAD reads 99.6 with one reduction).

**The other reds:** pins of the window/2 arithmetic (`test_congestion` 754 to 974 and 1271 to 1541, `test_prague` 261
and 296), the coarse share (`mixed.first` 169 against 170, `coarse.use` 963 against 970), `lowered >= 2` (1), the
PMTU fall and canary, SCReAM beside CUBIC, and `test_quic_congestion` 1963.
Arms saved: `~/cerid-track-c-build/arms/2026-12-05-standing-queue-discriminator-v12-arms.diff` (`CRD_FIU`, `CRD_DISC`).

## Next

1. CI: 47510340585 and 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12); the first run that
   holds 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 and c0b70434 (MSVC, ARM64, ASan, TSan, win-tidy).
2. Bulk gap (next batch): land version 12 as the cut plus the discriminator. Bound the Flow rows by an exact-timer
   host on the same row, not a fixed 85%. Trace the 250 us 32 KiB deficit and close it. Pin the window/2 cases to
   version 11 and add the cut's unit case (each cut, the round before, a full window, the minimum, CE, a Retry, the
   undo). Then trace the coarse share, `lowered`, PMTU, SCReAM and 1963. After that come the step with its five
   cases and `fuzz_quic_stream`, the asking row and the held writer.
3. Rotation: the startup chain (the flight-in-use note's Next 3), then the share's remedies, BBR (one batch in three,
   with a new oracle), ACK_FREQUENCY on by default, and the macOS waits.
4. Carried: the drain-excuse note's Next 4, single-datagram loss, and the served 60 Hz rows' turn-quantised RTT.
