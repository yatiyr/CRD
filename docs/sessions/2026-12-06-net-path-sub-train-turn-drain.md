# 2026-12-06: NET-PATH, the served 500 us host's 207 drops: a drain under one train, and a standing test that reads the turn's phase

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, first item). User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud
machine. No engine change landed. **CI:** nothing to fix (47602339862 has no failed job, 5 running; 47614891961 pending).

**HEAD, executor case, 1 Gbit/s, 1 MiB window, 50 us each way, first slow start's drops:** 50 us host 194 (served
194); served 500 us **207** (2 reductions); unserved 500 us 175; served 750 us 186; served jittered 500 us 150 (its
turn reads 484,197 ns, so `drained_turn()` is false for it and no arm below moves it).

**Cause 1 (arithmetic).** A 500 us turn drains 62,500 bytes (61,824 in whole datagrams), under one train (64,768), so
`turn_drain()`'s `bytes > m_quantum_max` never passes there and the lesson never fires. The trace: the cap grows to
129,536 at 1,021 ms and 259,072 at 1,028 ms, 2 and 4 times what a turn drains, and the drops come in the turns a
credit update releases (flight 584 to 780 KB in one turn at 1,030 ms).

**Cause 2 (the gate hides it).** Arm A, the gate removed: served 500 us 207 to 132, unserved 175 to 41. But the
jittered 1 ms rows fall (774,272 window 100.6 to 87.7 MB/s, 1 MiB 89.0): their lesson read 55,936 bytes at 1,051 ms
(turn 952 us). The trace of each counted instant (kept in `build/track-c-jittered-drain-trace.txt`): the head's RTT
over the base reads 0.87 to 1.02 ms on nearly every instant, and 1.8 to 1.9 ms on some. Those instants carry 22 to 130 KB at gaps of one or two turns, so
the link is about half idle. A 1 ms path against 1 ms turns 5% early or late puts each arrival just before or just
after a turn, so it waits about none or a whole turn. The standing test (half a turn over the base) reads that wait
as a queue. The 8-instant mean also summed instants that were not consecutive (1,026 to 1,048 ms: 55,936). This is
also where the carried 107 KB against 125 KB comes from: a consecutive run of 1,070 to 1,082 ms means 105,472.

**Arms, all held** (diff `build/track-c-sub-train-drain-arms.diff`). Gates fixed from HEAD first: served 500 us at
or under 194, every executor check passing, 750 us at or under HEAD.
- B, the lesson floored at one train: jittered 88.1 and 93.4 MB/s; fails.
- C, standing at the base plus 2.5 turns: jittered passes, but served 500 us 207, 750 us 193 with 1 reduction, and
  served jittered 60 Hz 11.2 MB/s (under 90%); fails, and is not taken further.
- D, B with the mean only over consecutive standing instants: served 500 us 132, unserved 47, 750 us 186, the
  jittered 774,272 rows pass; the jittered 1 MiB rows read 103.6 MB/s against the bound's 107.8 (phases 119.8); fails.

The tree and the WSL release tree were rebuilt from HEAD after the arms (the executor case passes).

## Next

1. CI: 47602339862 to its end, then the first run holding d60334c5 and 6525f887 (MSVC, ARM64, clang-cl, ASan, TSan,
   tidy). Fix any red first.
2. Bulk gap (its turn, two batches): the 16 KiB row's cautious start at 1.56 against 1.01 (a sender-side view, RFC
   9002 7.8's half-window rule, against a receiver led by its own read clock); the application-limited sender on a
   jittery path at version 14 (a new fixture); the credit-held note's Next 3.
3. This chain, next oracle (not another threshold): a standing test that does not read the turn's phase. Candidates: the peer's
   receive timestamps (`received_ns`), or bytes over a consecutive run checked against the delivery rate. Then arm D
   again. Carried: the version 13 note's Next 3 list.
4. Rotation, other item (due next): ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the
   coarse share. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it.
