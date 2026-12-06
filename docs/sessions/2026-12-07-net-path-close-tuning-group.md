# 2026-12-07: NET-PATH closes; its open tuning becomes the NET-PATH tuning group

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), closed Done; new rows [NET-TUNE.1](../ROADMAP.md#slice-net-tune.1)
to [NET-TUNE.15](../ROADMAP.md#slice-net-tune.15) and their parent [NET-TUNE](../ROADMAP.md#slice-net-tune). No
engine code, no run, no machine (0 h).

## User decision (2026-12-07)

<a id="user-order"></a>

Asked whether NET-PATH is enough for massively open-world games, DAWs, collaborative environments and the rest (the
operator answered yes), the user said: "If yes, we can close NET-PATH and move on! And remaining grinding stuff can be
separated as grinding rows ... in a separate place". Standing since 2026-11-01: "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" Nothing is dropped: every open item moved to a row with its gates and evidence.

## Before the close

- CI: no red from this track. The only completed red since the last read, 47637874725 (macos-x64-debug), is the fill
  case 1a370d031 fixed; its first hosted run, 47696320507, is still queued, and versions 17 and 18 have no finished
  hosted run (47703422322 pending). NET-TUNE.14 owns the macOS proof; the next batch audits both runs first.
- Version 18 (aa0e80875) meets version 17's jittered 60 Hz gate: 11.98 MB/s, 99 drops against 11.92 and at most 99.

## What moved

The one table holds no heading, so the group is the NET-TUNE rows after the network block's parents (after CRASH-FIX,
before IR-FUZZ) plus its section P02c in the [delivery plan](../design/delivery-plan.md). NET-PATH's history stays
byte for byte; its closing Remaining list opens with the pointer to the group, and every number in a new row was
checked by script against the old cell or the row's cited notes.
- .1 version 13's whole-turn-path slowdown (a known open item on main); .2 arm H's step trap; .3 version 18's turn
  match on real hosts and the rate step-down case; .4 coarse hosts' window runaway; .5 their loss episodes and probe
  drops; .6 fair share and the one-turn leader; .7 sub-millisecond turn bursts; .8 Prague; .9 BBR's Startup and the
  128-packet bound; .10 the written-ACK rule, the starved peer and the receive window; .11 ACK_FREQUENCY by default;
  .12 CPU per byte against msquic; .13 the board's remaining arms (quiche, p99 under loss and reordering, held
  memory); .14 host waits (Windows poll set, macOS runner); .15 real NICs and old Windows.
- Standing gates moved with their rows: BBR's peer-relative 30 ms queue check and absolute 1% drop bound (.9),
  `lowered >= 4` and thresholds fixed from HEAD before a candidate is read (.10, .11, the parent).

## Next

1. CI: 47696320507 (macOS fill fix, version 17) and a complete run carrying version 18 and this close; fix red first.
2. NET-REACH, next in table order. The NET-TUNE rows wait until the network block closes.
