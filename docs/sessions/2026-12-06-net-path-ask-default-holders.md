# 2026-12-06: NET-PATH, what holds ACK_FREQUENCY's default today

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation slot (ACK_FREQUENCY on by default, the
[60 Hz note](2026-12-06-net-path-coarse-stands-whole-turns.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to fix:
47639041061 has 31 jobs passed and one running; 47668094613 and 47651431097 wait in preflight.

**Holders, re-read (1d94050c2).** The QUIC harnesses took the option off by hand, so a flipped default measured
little through them; they now follow `QuicConnectionConfig`'s default. With it on, 1,315 of 1,324 release cases pass
and only the executor case fails. The 2026-12-05 set is gone: the dark path's probe bytes, the PMTU silences and the
LEO case pass asking; the refusal case's side without min_ack_delay is now off by itself; the tuned receive window
cases' version 13 teeth are held unasked (asking, version 13 resumes in none of their rows).

The executor's failures asking: the jittered 1 ms host at 93.3 and 97.3 MB/s against phase means of 109.4 and 120.1
(the 90% bound), its second half under 1.5 trains a turn; the 5% jittered 500 us host's least RTT past two turns
(957,930 against 957,636 ns); the 500 us jittered and 750 us hosts' first slow starts at 231 and 251 drops against the
50 us host's 185.

## Rule and prediction (committed before the run)

The executor case per arm, one process an arm, every transfer printed (rate, drops, reductions, first slow start's
drops, the server's ACK frames, the client's ACK_FREQUENCY frames). Arms: U (neither end asks), A (both ask, HEAD's
rule), A1 (threshold held at 1: only the delay and reordering asked), A2 (the peer's own 25 ms delay kept), A3
(reordering kept at 1), A4 (the queued share read from the smoothed RTT less the measured host turn, at least
min_rtt). The simulation is deterministic: one run an arm. A component is the lever when its arm brings every row
that A fails to within 2% of U's rate and no more drops than U, with A not; otherwise mixed and named row by row.

Prediction: the threshold. On a 1 ms host the smoothed RTT over min_rtt is the turns' wait, which
`quic_queued_packets` reads as queue, so the ask goes to 32 packets an ACK and a turn's 85 arrivals return two or three
ACK frames. A1 and A4 return to U on the jittered rows; A2 and A3 stay with A (the asked delay, about 0.75 ms, is under
a turn; the path neither reorders nor drops below the queue).
