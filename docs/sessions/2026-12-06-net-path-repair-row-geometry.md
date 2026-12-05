# 2026-12-06: NET-PATH, the repair row's queue set from its buffer; the executor's fits row is a cliff on HEAD

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the
[feed trace note](2026-12-06-net-path-turn-drain-feed-trace.md)'s Next 3). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug at fffba3a2 plus
scratch knobs (queue, delay, window and a repair-clause switch), all removed; no cloud machine; no engine change.
**CI:** nothing to fix. Run 47570884197 has no failed job and 18 jobs still running. Run 47572037500 is pending.

**Repair row, restated (landed).** The queue was chosen from a sweep of HEAD, not fixed in advance: five queues
first, then neighbours. It is three quarters of the 128 KiB send buffer, so the buffer overflows it by 32 KiB whatever
the packets' fill (an ACK frame is about 4% of a packet, about 5.7 KB of queue). The `HeldRun` values are HEAD's, with
and without the repair clause (`repair_held` forced false):

| queue | overflows | asks | B/s | asks without the clause | B/s without |
|---|---|---|---|---|---|
| 128 KiB (old) | 2 | 3 | 1,198,235 | 2 | 1,190,301 |
| 112 KiB | 27 | 21 | 1,202,966 (0 lowerings: fails) | 2 | 1,204,538 |
| 100 KiB | 40 | 25 | 1,202,697 | 1 | 1,204,270 |
| **96 KiB** | 24 | 22 | 1,197,876 | 2 | 1,183,780 |
| 90 KiB | 51 | 25 | 1,202,813 | 1 | 1,204,409 |

At 96 KiB every check passes on HEAD (313 lowerings). Without the clause, `immediates >= 3` and the 95.5% rate both
fail. 96 KiB is the only measured queue where the rate bound has a tooth: its rate is 0.4% under both neighbours'. At
90 and 100 KiB only the asks show the clause, and the comment says so. No bound changed. HEAD passes every check from
90 to 106 KiB (104 KiB: 36 overflows, 24 asks, 168 lowerings; 106: 32, 19, 139), which covers the fuller packets'
equivalent of about 104 KB. At 108 and 110 KiB it overflows 30 and 29 datagrams with 20 and 17 asks, but lowers
nothing and fails `lowerings >= 1`. That cause is not yet traced.
`[ack-frequency]` passes in release (12 cases), and the case passes in debug. Tidy (LLVM 22) is clean.

**Executor, the window-that-fits row (HEAD, delay knob only, window fixed at the 1 ms path's 774,272 bytes), MB/s,
exact against jittered:** 0.94 ms 120.2/120.3; 0.95 119.6/120.1 (68 drops, 1 reduction jittered); 0.96 119.9/120.1;
**0.98 119.9/106.3, which fails the 90% check on HEAD**; 1.00 105.3/100.6; 1.02 99.4/96.2; 1.04 99.0/96.1; 1.05
98.0/96.5; 1.06 98.0/96.0; 1.08 98.1/96.6. Above 1 ms the 1.5-trains-a-turn check fails: the path holds more than
the window. With the window set to each path's hold: 0.5 ms 102.9/119.9; 1.45 106.8/119.6; 1.5 119.8/120.3; 1.55
119.7/120.0. At 2.5 ms the run stops on the fixture's 512-flight limit (`m_count < kFlights`), not the engine.
The exact host is the outlier wherever its arrivals tie with its turns. The arm's jittered fall (-1.6%
at 1.00 ms) sits inside this map, so the fits check needs a restatement fixed before the arm is read again.

## Next

1. CI: 47570884197 (the first run holding 30f4f2a0 and fa462250; the asking bound has no margin), then 47572037500.
2. Bulk gap, batch two. First, restate the executor's fits check by a rule set from the turn mechanism and HEAD's map
   above, with teeth (version 10's one train a turn). Then SCReAM's low mode: the event that the blind run's 52 KB
   skips, traced on the arm; why the repair row lowers nothing from 108 KiB; the 0.95 ms jittered fits row's 68
   drops. Then the arm with fuzz, debug, public-checks, tidy, the split link and loopback boards;
   the flag deleted; a lost-report case only the ride repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip,
   `immediates` at padding 40, and the feed-trace note's Next 2 to 4.
