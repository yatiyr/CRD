# 2026-12-06: NET-PATH, the 750 us host's window runs to 1.17 GB on a 20 ms path; arm G's rule before its run

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[credit-step note](2026-12-06-net-path-credit-step-trap.md)'s Next 2). User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing
to fix: 47639041061 runs 13 jobs, none failed; 47651431097, 47667509389 and 47668094613 wait in their preflight behind
it (ordinary hosted queueing, no missing runner).

**The chain's labels, re-read on HEAD (version 16).** A scratch `Flow` table (1 Gbit/s, 10 s, NewReno and CUBIC, one
way 10 and 20 ms, queues 256 and 512 KiB, turns exact, 50, 500, 750 and 1,000 us; versions 12, 13, 16) defines two
carried items: "750 us over 20 ms keeps 0 reductions on 876 drops" is the 20 ms round trip, 256 KiB row, and it stands
on HEAD for both controllers (876 drops, 0 reductions, 93.25% of the link, window 1,165,720,800 bytes); and "the window
left above the cap's flight" (RFC 9002 section 7.8) is the same mechanism: every loss there is a train probe's, so slow
start never ends, and the pacer and train cap, not the window, hold the flight. The 1 ms host's 40 ms, 512 KiB row
reads 0 drops and a 1.16 GB window; its 256 KiB row 432 MB. The served 500 us item (207 against 194) closed with
version 16 (132; the executor case pins version 15's 207 above the 50 us host's).

**Arm G (rule, fixed before its run).** On a host whose turn the drain reads (`drained_turn()`: version 13 on, the
train cap kept, a turn of half a send quantum or more; it reads no rate the rule lowers), a round the window held no
send grows the window only while the largest flight of the round or the round before reached half of it (RFC 7661
section 4.3; Linux's `tcp_is_cwnd_limited`). Finer hosts are unchanged.

**Gates (from HEAD and the mechanism, before the arm is read).** (1) Every 500, 750 and 1,000 us row of the table:
largest window at most twice the path's hold (bandwidth-delay product, queue and one 64,768-byte train). (2) Every row
the arm moves, in the table and the 400-row grid: at least 98% of HEAD's rate and no more drops; a row whose HEAD
window passed gate 1's bound (a window the path cannot hold) is held instead to the exact-timer host on the same path
in the same run, at least 98% of its rate and no more drops. (3) `[congestion],[net-path],[quic-connection]` pass on
release.

**Prediction.** 750 us rows: largest window under 6 MB at 20 ms and under 11 MB at 40 ms, rate within 1% of HEAD,
drops within 5%, reductions unchanged (probe classification is untouched); 1 ms NewReno at 20 ms and 256 KiB near the
exact host's 65%; exact and 50 us rows identical.

## Arm G's result: held (gates 1 to 3 miss; the prediction missed on two 750 us rows)

- Windows: six of eight 750 us rows keep HEAD's rate, drops and reductions to the digit, their windows 7.6 to 15.3 MB
  (HEAD 1.17 GB); the 40 ms 256 KiB pair moves (NewReno 86.1% to 76.7%, cuts 5 to 2; CUBIC 86.1% to 83.4%, 5 to 4;
  windows 3.8 and 4.2 MB). Table 500 and 1,000 us rows end at 2.0 to 11.0 MB (HEAD up to 1.16 GB).
- Grid: 65 rows move; drops fall on 59 (33,756 to 25,750) and rise on 6 (1 Gbit/s 0.1 ms 512 KiB 481 to 832). Five
  lose over 2% of HEAD's rate, two under 98% of the exact host (NewReno 100 Mbit/s 40 ms 1 ms 128 KiB 92.9 to 84.1
  against 87.2; CUBIC 100 Mbit/s 0.2 ms 60 Hz 256 KiB 90.1 to 84.3 against 100.0); NewReno 1 Gbit/s 20 ms 256 KiB 1 ms
  88.0 to 66.3 (exact 65.0). Table: NewReno's 500 us rows at 40 ms fall 94.2 to 59.6 and 84.4 to 57.6 (exact 51.9,
  50.8). Gate 1 as written also misses (its bound left out slow start's step past twice the flight and a 60 Hz turn's
  burst; kept, not restated).
- The table's largest windows were not read (Catch2 wrapped the line); gate 1 and the artefact test there used
  end-of-run windows, which can sit far under the peak (the grid's 1 ms row: 2.6 MB at the end, 16.9 MB at its peak).
- Cases (release, 465): 3 fail, 16 assertions: the 64 KiB 500 us executor assertion (27.0 against 29.7 MB/s), the
  version 15 whole-turn case's 1 ms 1 Gbit/s 20 ms 256 KiB row (66.3% against 85%), and 14 in the version 13 lesson case
  (the scratch arm read `drained_turn()`, versions 13 to 16; a landed rule is version 17's).
- 250 us hosts (outside `drained_turn()`) still reach 1.21 GB on 16 grid rows.
- Held as `build/track-c-arm-g-held.diff`; tree restored, track release tree rebuilt from HEAD (executor case passes).
- Chain labels: this batch defined "750 us over 20 ms" and "RFC 9002 7.8 with 2196 `Flow`" (one mechanism, above) and
  closed the served 500 us item; the other labels stay as carried.

## Next

1. CI: 47668094613's macOS lane (the kqueue set's first run), then 47651431097. Fix every red first.
2. Regression (first priority), as the credit-step note's Next 3: arm H's misses, each with a new oracle, rule first;
   land H only with every gate met (the 4 MiB never-fills board, loopback and netem boards, libFuzzer, debug and clang).
3. Window runaway (this chain's next rotation): first re-read the table's peak windows (HEAD and G) unwrapped; then a
   growth rule for every host the cap or pacer holds (250 us included), judged per row against HEAD and the exact host
   by one rule fixed first, with the 500 us 40 ms rows' and the 64 KiB 500 us case's mechanism traced.
4. Rotation after it: ACK_FREQUENCY on by default with its four connection tests.
5. Carried from the credit-step note's Next 4: the 2 ms and 3 ms 1 MiB rows' lesson, the 1 MiB 1 ms row's 130,000 to
   140,000, the grid, the stamped 1 ms row, the trace's `A` events, the DS trace's short instants; the DS note's Next
   4-5 (the jittered 1 ms estimator, version 12's mislabel, the in-phase tie, the 60 Hz short cap, 750 us 119.33; the
   cap band's credit resonance, a standing-queue proof, the frame-host note's Next 3, the version 14 guard note's
   Next 2-4, the coarse share's host interleave, random-loss 1% and 0.01% rounds, BBR one in three).
