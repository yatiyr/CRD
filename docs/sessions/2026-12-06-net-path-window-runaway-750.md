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
