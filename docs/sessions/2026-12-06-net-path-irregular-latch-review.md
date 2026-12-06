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
