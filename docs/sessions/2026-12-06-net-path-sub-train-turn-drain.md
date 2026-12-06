# 2026-12-06: NET-PATH, the served 500 us host's 207 drops: a drain under one train, and a standing test that reads the turn's phase

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3, first item). User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud
machine; no engine change landed. **CI:** nothing to fix (47602339862 no failed job, 5 running; 47614891961 pending).

**HEAD, executor case (1 Gbit/s, 1 MiB window, 50 us each way), first slow start's drops:** 50 us host 194 (served
194); served 500 us **207**; unserved 500 us 175; served 750 us 186; served jittered 500 us 150 (its turn reads
484,197 ns, so `drained_turn()` is false and no arm below moves it).

**Cause 1, measured.** A 500 us turn drains 61,824 bytes in whole datagrams, under one train (64,768), so
`turn_drain()`'s `bytes > m_quantum_max` never passes and the lesson never fires: the cap grows to 129,536 at 1,021 ms
and 259,072 at 1,028 ms. Drops come in turns whose flight jumps (584 to 780 KB at 1,030 ms; a credit release is
inferred, credit was not traced). Arm A, the gate's one-line removal: served 500 us 132, unserved 41.

**Cause 2, the gate hides it.** Under arm A the jittered 1 ms rows fall (774,272 window 100.6 to 87.7 MB/s, 1 MiB
89.0): the lesson read 55,936 bytes at 1,051 ms. A trace of each counted instant under arm B
(`build/track-c-jittered-drain-trace.txt`) measured heads 0.87 to 1.02 ms over the base (some 1.8 to 1.9) on instants
carrying 22 to 130 KB at gaps of one or two turns, the link about half idle. Inferred: a 1 ms path against 1 ms turns
5% early or late lands each arrival just before or after a turn, a wait of none or a whole turn that the standing test
(half a turn over the base) reads as a queue. The 8-instant mean also summed instants that were not consecutive (1,026
to 1,048 ms: 55,936); a consecutive run (1,070 to 1,082 ms) means 105,248, near the carried 1 MiB row's 107 KB
(a link not shown).

**Arms, all held** (B to D in `build/track-c-sub-train-drain-arms.diff`); gates fixed from HEAD first: served 500 us
at or under 194, every executor check passing, 750 us at or under HEAD.
- B, the lesson floored at one train: jittered 88.1 and 93.4 MB/s.
- C, standing at the base plus 2.5 turns: served 500 us 207, 750 us 193 with 1 reduction, served jittered 60 Hz
  11.2 MB/s; a threshold variant, not taken further.
- D, B with the mean over consecutive standing instants only: served 500 us 132, unserved 47, 750 us 186, jittered
  774,272 rows pass; jittered 1 MiB 103.6 MB/s against the bound's 107.8.

The tree and the WSL release tree were rebuilt from HEAD afterwards (the executor case passes).

## Next

1. CI: 47602339862 to its end, then the first run holding d60334c5 and 6525f887 (MSVC, ARM64, clang-cl, ASan, TSan,
   tidy). Fix any red first.
2. Bulk gap (two batches): the 16 KiB row's cautious start at 1.56 against 1.01; the application-limited sender on a
   jittery path at version 14 (a new fixture); the credit-held note's Next 3.
3. This chain: first test the phase reading (prediction first: on a path out of phase with the turn, the counted
   instants with an idle link disappear; if they stay, the phase explanation is wrong); then a standing test that does
   not read the phase (`received_ns`, or a consecutive run's bytes against the delivery rate) and arm D again.
   Carried: the version 13 note's Next 3 list.
4. Rotation, other item (due next): ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse
   share. NET-DEBUG: per-cause blocked time as msquic's stream statistics report it.
