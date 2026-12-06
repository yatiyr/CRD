# 2026-12-06: NET-PATH, arrival stamps do not undo version 13's cost on whole-turn paths

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the [turn-phase note](2026-12-06-net-path-turn-phase-standing.md).
User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
linux-gcc-release; no cloud machine. **CI:** nothing to fix (47619381047 has no failed job, 8 jobs running; 47630193674
pending). **No engine code landed.** Version 13's regression is still live on main.

**Prediction, written before the run:** with each datagram read at its arrival (the RTT sample's end, the ACK delay
counted from receipt, a train head's RTT less the frame's ACK delay), the jittered host meets the held phases bound on
the 2 and 3 ms paths (99.3, 105.1, 101.0, 89.6 MB/s). **Result: it misses.** Executor case, default policy, 32 MiB;
each cell is MB/s (drops) for the jittered host, then the exact 1 ms host with the window that fits and 1 MiB:

| arm | 2 ms fits | 2 ms 1 MiB | 3 ms fits | 3 ms 1 MiB | exact 1 ms |
| --- | --- | --- | --- | --- | --- |
| HEAD (stamps off) | 91.8 | 90.4 | 82.1 | 81.8 | 108.8, 120.5 (128) |
| stamped, head less the frame's ACK delay | 87.7 | 87.8 | 90.4 | 80.2 | 100.2, 100.6 |
| stamped, head ends at the arrival (B) | 77.0 | 83.1 | 97.1 | 77.4 | 108.8, 120.4 (43) |
| receive timestamps on, nothing else (T) | 91.8 | 90.4 | 82.2 | 81.8 | 108.8, 119.9 (128) |
| head from the peer's receive time, at the turn (D) | 113.0 (69) | 109.0 | 115.3 | 107.1 | 105.3, 107.9 (128) |
| D, stamped | 100.1 | 102.3 (65) | 95.5 (5) | 85.9 (48) | 101.7, 119.5 (43) |

**What it shows:** the ACK delay belongs to the frame's largest packet, so taking it off a head leaves the frame's
arrival span (up to a turn of data) in the head: the exact 1 ms host then learns 104,512 bytes a turn nine times
where 125,000 drain. Without it (B) the peer's whole wait stays in the head. A head timed by the peer
(draft-ietf-quic-receive-ts, 32 times an ACK frame: 38 to 256 of 259 to 369 heads timed) clears the four bounds
when read at the turn, but costs the exact 1 ms 1 MiB host 12 MB/s and the 2 ms fits row's drops (69 against 67),
and a peer without the extension gets nothing. Outside D the jittered host's lessons on the 2 and 3 ms paths read
70,656 to 111,872 bytes a turn: the learned drain is low, not only the standing test.

Held: `build/track-c-arrival-stamps-held.patch` (the arrival plumbing through `QuicConnection::receive`,
`QuicRecovery::on_ack`, `CongestionPacket::answered_ns`, the fixture's `Net::stamped`, arms B, D and T, the probe and
the held oracle). Arm C, a stamped recovery with the head on the turn, never ran (its edit missed); its rows are none.
The WSL track mirror and release tree were rebuilt from HEAD afterwards.

## Next

1. CI: 47619381047's last jobs, then the first finished run holding 61c45b5a9 onward (MSVC, clang-cl, ARM64, ASan;
   version 15). Fix any red first.
2. The regression (never regress), through the drain's byte and gap accounting first: why a stamped exact 1 ms host
   whose heads read the queue exactly learns 104,512 bytes a turn of 125,000; then arm C run as written; the held
   oracle lands only with the fix and with real socket stamps (`SO_TIMESTAMPNS`, `SIO_TIMESTAMPING`, `SO_TIMESTAMP`).
3. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D measured on arrival times; the
   frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave.
