# 2026-12-06: NET-PATH, the design review's irregular-host latch tested against the bottleneck

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression. User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. CI: nothing red (47635552720 passed;
47651431097 and 47657944584 not started). Rules and predictions were committed before each run (f1581842b, 25ff6e1b1).

**Not a repeat:** the [feed-trace note](2026-12-06-net-path-turn-drain-feed-trace.md)'s least-head window stood as a
whole on every host; (b) gates each instant behind a latch. Kill criteria and gates as the review stated them.

**Stage 1, both killed.** (b), replayed on HEAD's traces (`build/b17.py`, joined to the simulated link): on the
jittered rows it counted instants on an idle link, 76 of 80 (2 ms), 139 of 152 (3 ms), 28 of 103 and 34 of 81 (1 ms),
with heads under half a turn queued; on every exact row it counted nothing (8 heads never all stand), so it reads no
real queue; its 1 ms means (167,530, 174,535) pass the link. Latch (a) (longest less shortest over turn/32) fired on
exact hosts: the served 500 us host, Prague's 60 Hz and 500 us rows, the grid: a skipped turn is a gap of two.
**Pin sweep:** jittered 3 ms fits reads 105.7 to 109.9 MB/s at 110,000 to 114,000, 96.0 at 116,000, 94.7 to 95.7 up
to 200,000, then 113.4 (38 drops) at 250,000; the flip lies between 114,000 and 116,000.

**Stage 2:** latch (a'), a gap more than shortest/32 from a whole number of shortest gaps. It never latches on the
exact 1 to 3 ms, served 500 and 750 us or 60 Hz rows, and latches on every jittered row before its first lesson
(1,019 to 1,037 ms); the grid's mixed 100/150 us hosts and synthetic `[congestion]` hosts latch (the arm then needs
the drained_turn() gate the review named). Exact rows byte-identical under both arms. MB/s (drops):

| arm | jittered 2 ms fits, 1 MiB | jittered 3 ms fits, 1 MiB | jittered 1 ms fits, 1 MiB | 60 Hz jittered, served |
|---|---|---|---|---|
| HEAD | 91.8, 90.4 | 82.1, 81.8 | 118.9, 117.3 | 11.92 (138) |
| D (quarter growth) | 91.8, 90.4 | 82.1, 81.8 | 118.9, 117.3 | 11.86 (175) |
| DS (and past_waits stands) | **119.5, 119.6** | **113.2, 105.0** | 98.9, 118.6 (33) | 11.60 (264) |

**Held** (`build/track-c-irregular-latch-held.diff`). DS meets all four held gates (99.3, 105.1, 101.0, 89.6) with no
drop, but fails the jittered 1 ms rows (the executor case's phase and reduction checks) and costs the 60 Hz jittered
row 126 drops; D alone moves nothing but 60 Hz. Predictions for D and DS met; stage 1's missed. The 1 ms rows need
an early slow-start exit, which withholding their sender-limited lesson removes.

## Next

1. CI: the first finished run holding version 16 (47651431097) and 47657944584. Fix every red first.
2. Rotation (owed next, the startup-chain slot): the version 13 note's Next 3.
3. The regression: DS plus a sender-limited reading that ends slow start without cutting the cap (the 1 ms rows'
   early exit), gated on drained_turn(); then the 60 Hz jittered row under it, the grid, and the stamped 1 ms row.
4. Carried: ACK_FREQUENCY default; macOS kqueue ready set and hang-up wake; the cap band's credit resonance (the
   114,000 to 116,000 flip); a standing-queue proof; the growth rule; the frame-host note's Next 3; the version 14
   guard note's Next 2-4; the coarse share's host interleave; random-loss 1% and 0.01% rounds; BBR (one in three).
