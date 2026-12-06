# 2026-12-06: NET-PATH, the design review's irregular-host latch tested against the bottleneck

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression. User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. CI: nothing red (no run on main finished
since 47635552720 passed; 47651431097, 47657944584 queued or pending).

**Not a repeat.** The [feed-trace note](2026-12-06-net-path-turn-drain-feed-trace.md)'s least-head window stood or
fell as a whole on every host and failed on the exact 1 ms row; rule (b) gates each instant, resets on a break and,
behind latch (a), never runs on a regular host.

**Rules, committed before the runs.** A head is an acknowledged train head (train 0); its excess is its RTT over the
running least head RTT; the last 8 heads are the 8 latest in ACK order, every head counted.
- (a) Latch: the paced gaps' ShortestGap also keeps the longest of the same 8 gaps; a host is irregular, for good,
  once a published window's longest less shortest exceeds the shortest / 32.
- (b) Offline over HEAD's traces (`build/b17.py`): an instant's bytes count only while the least excess of the last
  8 heads reaches half a turn; a break resets sum and count; every 8 counted instants publish their mean. Kill if a
  counted instant on a 2 or 3 ms row idles the link (over 2% of its gap) or carries a head under half a turn queued,
  or if the means read on real queues (the exact 2 and 3 ms rows) average outside 100,000 to 118,000.
- Latch kill: an exact row (1, 2 and 3 ms; served 500 and 750 us; 60 Hz; `[congestion]`; `[.grid]`) that latches,
  or a jittered row that latches after its first lesson.
- If (b) dies, the review's alternative as env arms in one build: (d) on an irregular host an untaught cap above one
  train grows by a quarter (whole datagrams) a proving round instead of doubling; `AD` = (a)+(d), `ADS` = (a)+(d)
  with past_waits as the drain's standing test (arm S). Gates unchanged: jittered 2 and 3 ms 99.3, 105.1, 101.0 and
  89.6 MB/s with the exact host's drops (67, 18, 0, 0), both jittered 1 ms rows at 117 or more with no drop; exact rows
  byte-identical to HEAD with the arm on.

**Predictions.** Exact rows never latch; jittered rows latch at their first publish, before any lesson. (b) counts
almost nothing on the jittered 3 ms rows (no mean, as arm O) and withholds the jittered 1 ms rows' only lesson; on the
exact rows it reads 118,000 to 126,000, outside the band: killed by its own criterion. `AD`: the jittered rows as HEAD
(the under-read lesson still cuts them). `ADS`: 3 ms jittered rows over their gates, the 1 ms 1 MiB row's 53 drops
fewer but not none: held.

**Results, stage 1: both killed.** (b) on the jittered rows counted instants on an idle link: 76 of 80 (2 ms rows),
139 of 152 (3 ms rows), 28 and 34 of 103 and 81 (1 ms rows), heads under half a turn queued on 77, 139, 59 and 69;
on every exact row it counted nothing (8 heads never all stand), so it reads no real queue at all. Its 1 ms means
(167,530 and 174,535) pass the link: bunched instants. Latch (a) fired on exact hosts: the served 500 us host (gaps
500 and 1,000 us), Prague's 60 Hz and 500 us rows (16.7 and 33.3 ms), the grid (50 and 100 us) and `[congestion]`;
a skipped turn is a gap of two. Jittered rows latched before their first lesson (1,019 to 1,037 ms); 60 Hz jittered
latched; 750 us and exact 1 to 3 ms did not. Predictions missed on all three counts.
**Pin sweep** (MB/s, no drops unless named): jittered 3 ms fits 105.7, 108.9, 109.9 at 110,000 to 114,000, then
96.0 at 116,000 and 94.7 to 95.7 up to 200,000; 113.4 (38 drops) at 250,000 and 112.7 (109) at 400,000. Its 1 MiB
twin stays 104.8 to 109.5. The flip sits between 114,000 and 116,000; exact 3 ms rises smoothly to 118.8.

**Stage 2 rule, committed before its run.** Latch (a') replaces (a): a window is irregular when any of its 8 gaps
lies more than shortest / 32 from a whole number of shortest gaps (a skipped turn is not irregular). Arms `D` and
`DS` as above on (a'). Teeth: every exact row, served 500 and 750 us, 60 Hz exact and the executor case's checks equal
HEAD. Predictions: (a') never latches on those and latches on every jittered row before its lesson; `D` leaves the
jittered 2 and 3 ms rows within 2 MB/s of HEAD (the under-read lesson still sets the cap): held; `DS` puts the 3 ms
jittered rows over their gates with no drop, and the 1 ms 1 MiB row's 53 drops (arm S) fall but not to none: held.
