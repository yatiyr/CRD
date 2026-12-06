# 2026-12-06: NET-PATH, arm H costs nothing at a fixed cap; its misses are the drain lesson's datagram

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (the
[credit-step note](2026-12-06-net-path-credit-step-trap.md)'s Next 3: arm H's misses, a new oracle each). User decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD
AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix: 47639041061 has 23 jobs
passed and 9 running, none failed; 47651431097 and 47668094613 wait in preflight.

**Reproduced first.** One binary with arm H behind a switch gives the held note's numbers to the digit (HEAD: 2 ms fits
jittered 91.80, 1 ms fits jittered 118.93, exact 1 ms 1 MiB 120.54 with 128 drops, served jittered 500 us turn 484,197
and minimum RTT 952,823; H: 90.38, 118.80, 119.99 with 128, 480,810 and 963,000).

**Oracle 1, the cap pinned at 125,000 (the link's turn).** HEAD against H: 2 ms fits jittered 120.23 and 120.23, 1 ms
fits jittered 120.14 and 120.14, exact 1 ms 1 MiB 119.96 and 120.01, 3 ms fits jittered 95.0 and 116.7, 0 drops each.
At a fixed cap H costs nothing on any missed row, so its misses come from the cap's own reading.

**Oracle 2, credit and ACKs.** The sender's turn ends are the pacer's on every row (2 ms: 426 and 428 of 435), credit
3 and 3; second-half ACK frames 11,621 and 11,631, server datagrams 182 and 185. Not credit and not ACK load.

**Oracle 3, the lessons (`longest > turn_drain()`, each `L` drain / longest train / cap).** 1 ms fits jittered:
identical in both arms (one, 107,456 / 126,592), so its 0.1% is not a lesson. 2 ms fits jittered: HEAD one (80,960),
H a second at 1.37 s, 95,680 / 97,152: a train one datagram (1,472 bytes) past the reading. Exact 1 ms 1 MiB: HEAD three
at 125,120 (trains 5,888 and 7,360 past it); H five, two of them reading 123,648, one datagram under the link's 125,120
a turn, against trains exactly one datagram past. The drain is read in whole datagrams an ACK instant, and H's moved
instants read it one datagram low; a train one datagram past such a reading proves no outrun.

## Arm R (rule and prediction, committed before its run)

Rule: the lesson is taught only by a train more than one datagram past the drain read (`longest > turn_drain() +
datagram`), the reading's own resolution. Prediction: HEAD with R is identical to HEAD on the four rows and the served
500 us row (their lessons' trains are 5,888 bytes or more past). H with R: 2 ms fits jittered at least 91.80 (the
second lesson goes), exact 1 ms 1 MiB at least 120.54 with at most 128 drops (the 123,648 lessons go), 3 ms fits
jittered at least 82.1; 1 ms fits jittered stays 118.80 (a miss R does not touch, so H stays held). Gates for any
landing (a version 17 rule): every grid row R moves at 98% of HEAD's rate or more with no more drops, and
`[congestion],[net-path],[quic-connection]` pass on release.
