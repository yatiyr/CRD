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
at 250 us over 20 ms (93.7 to 63.6 NewReno against the exact host's 58.5). The cut host trails the exact host by
0.6 to 2.1 points on the 80 to 100 Mbit/s rows, and most at 250 us, 32 KiB, 2 ms (74.8 and 85.3 against 82.6 and
92.9; HEAD 99.6 with one reduction).
**The 28 failed assertions** (gated run; its executor rows match the table): 16 in cases the flight-in-use note
listed as window/2 pins (`test_congestion` 945 to 973, 1342 to 1343, 1432 to 1447, 1540); 12 behavioural: 799
(version 8 against 7 with exact timers on a 12 KB queue, 0.03% and 0.08% under), the 20 ms Flow row (2196, both),
the coarse share (`mixed.first` 169 against 170, `coarse.use` 963 against 970), `lowered >= 2` (1), Prague 296,
PMTU 1055, 1277 and 1278, SCReAM 605.
Arms: `~/cerid-track-c-build/arms/2026-12-05-standing-queue-discriminator-v12-arms.diff`.

## Next

1. CI: 47510340585 and 47514834890 (TSan ring, public-checks board time, win-debug-scalar DX12); the first run that
   holds 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2 and c0b70434 (MSVC, ARM64, ASan, TSan, win-tidy).
2. Bulk gap (next batch): land version 12 (cut plus discriminator): Flow rows bounded by an exact-timer host on the
   same row; the 250 us 32 KiB and 80 to 100 Mbit/s deficits traced and closed; 799 met; the 16 pins read and kept
   at version 11 with the cut's unit case; then the share, `lowered`, Prague, PMTU, SCReAM; the one-turn leader's
   zero reductions as the discriminator's oracle; the step (its five cases, `fuzz_quic_stream`, PMTU one-end 1114).
3. Rotation: the startup chain (flight-in-use note's Next 3); the share's remedies, BBR (one in three, a new oracle),
   ACK_FREQUENCY on by default, macOS waits.
4. Carried: the drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz
   rows' turn-quantised RTT; the asking row and the held writer.
