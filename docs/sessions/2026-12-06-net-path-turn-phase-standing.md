# 2026-12-06: NET-PATH, the standing test reads the turn's phase, and version 13's lesson costs whole-turn paths

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain slot (the
[sub-train drain note](2026-12-06-net-path-sub-train-turn-drain.md)'s Next 3). User decision (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, -debug and -public-checks; no cloud
machine. **CI:** nothing to fix (47619381047 has no failed job, 10 jobs running; 47627791534 pending).

**Landed:** 29d6c2e1, `turn_burst` reads one `turn_reach` division (the last note's Next 0). Every version's burst is
the same by construction. Release crd-net-tests passed 1,314 cases (8 skipped), debug `[congestion]` passed 48 cases,
and interop against ngtcp2, picoquic and msquic plus the board check passed 4 of 4 on public-checks.

**Prediction, written before the run:** on a path whose round trip is not a whole number of turns, the jittered 1 ms
host's standing turns with an idle link disappear. **Result: it holds.** Executor case, 1 Gbit/s, 512 KiB queue,
32 MiB, NewReno (CUBIC reads the same in these window-bound rows). Each cell is counted standing turns / median head
excess (us) / MB/s:

| one way | exact host | jittered host | jittered, gate removed (arm A) |
| --- | --- | --- | --- |
| 1 ms | 11-13 / 1000 / 108.8-120.5 | 156-165 / 995-1014 / 117.3-118.9 | 189-192 / - / 87.7-89.0 |
| 1.25 ms | 15-33 / - / 104.3-113.7 | 20-23 / 1146-2011 / 111.7-113.1 | unchanged |
| 1.5 ms | 18-33 / - / 114.9-115.8 | 12-24 / 1168-1960 / 106.7-111.0 | unchanged |
| 2 ms | 13-16 / 1000 / 111.7-117.3 | 202-211 / 989-994 / 90.4-91.8 | 211-327 / - / 59.8-63.5 |
| 3 ms | 0-1 / 1000 / 109.6-118.2 | 263-264 / 982-984 / 81.8-82.1 | not run |

**Regression found:** version 13's lesson costs the 2 and 3 ms in-phase rows. Version 12 reads 98.2, 99.6, 113.4 and
106.9 MB/s; HEAD reads 91.8, 90.4, 82.1 and 81.8. The lesson reads 78 to 96 KB a turn, where the link drains 125 KB.
HEAD also fails the case's own "more than 1.5 trains a turn" check on these rows.

**Oracle, held** in `build/track-c-phase-oracle-held.patch` because HEAD fails it. It applies the 1 ms check's
phases bound (90% of the exact hosts' harmonic mean, 50 us either side) to the 2 and 3 ms paths. HEAD reads 91.8,
90.4, 82.1 and 81.8 against bounds of 99.3, 105.1, 101.0 and 89.6. Version 12 would miss the first row (98.2 against
99.3). The probes are in `build/track-c-phase-probe.diff`.

**Cause and remedy:** each RTT sample carries the wait for the next turn at both ends. On a whole-turn path with
jittered turns, that wait is either none or a whole turn, so no threshold on head excess separates it from a queue:
real queues at 1.25 ms also read 1.1 to 2.2 ms. The remedy is to take the host's turn out of the sample itself. Each
datagram's arrival time would come from the socket (Linux `SO_TIMESTAMPNS` through `recvmmsg`, `SO_TIMESTAMP` on macOS,
`SIO_TIMESTAMPING` on Windows) and feed both the sender's RTT sample end and the receiver's ACK delay (RFC 9000 section
13.2.5 measures from receipt). `QuicRecovery::on_received` already keeps a per-datagram time; today it is the turn's.

## Next

1. CI: 47619381047's last jobs, then the first finished run holding 61c45b5a9 onward (MSVC, clang-cl, ARM64, ASan;
   version 15). Fix any red first.
2. The regression above (never regress): arrival times through `ReceivedDatagram`, the host, `QuicConnection::receive`
   and the executor fixture, then the held oracle landed with the fix; the 1 ms check, the startup executor rows and the
   grid kept; boards in MiB per CPU-second at both ends.
3. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D, now measured on arrival times; the
   frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave (QuicHost drains
   each due connection whole: read in this batch).
