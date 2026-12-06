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
cases' version 13 teeth are held unasked (asking, version 13 resumes in none of the jittered case's six rows and not
at 128 KiB in the deep-buffer case). Correction: the datagram backlog case still passed 0 for the option; it now
follows the default too and passes asking.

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

## Result, step 1 (`build/track-c-ask-default-arms.diff`)

Jittered 1 ms host, fits and 1 MiB windows (MB/s; same for NewReno and CUBIC): U 118.9 and 117.3, A 93.3 and 97.3, A1
118.9 and 117.3 (identical counts), A2 and A3 as A, A4 108.2 and 118.8 (16 drops, 1 reduction against U's none). The
served 5% jittered 500 us host: U 248 drops (150 first), A 334 (231), A1 and A4 as U. The threshold is the lever there,
as the lever was predicted, but the mechanism is deduced, not traced, and two parts of the prediction missed: A4's
turn-net share closes it only partly (adding a reduction), and asking cuts no ACK frame on these rows (the server writes one a turn:
335 a run unasked, 425 asking). Not predicted: the served 750 us host's first slow start drops 251 under A and under
every arm (U 186), so A1 still fails it (the 50 us host's 194 under A1, 185 under A). Elsewhere asking is level or
better (unserved 500 us at 64 KiB: 32.7 to 39.8 MB/s).

## Step 2 (rule and prediction, committed before its run)

Arms on the whole case, both ends asking: A5 asks RFC 9000's own rule (threshold 1, the peer's 25 ms, reordering 1),
leaving the frame, the receiver's idle ACK (section 6.1) and the sender's asked delay; A6 is A5 without the idle ACK;
A7 is A1 without it; A8 is A without it. The 750 us served row's lever is the idle ACK if A6 and A7 return to U's 186
first drops and A5 stays at 251; if A6 stays at 251 the cause is the frame or the sender's side.
Prediction: the idle ACK (A6 and A7 at 186; A8 still fails the jittered rows by the threshold).

## Result, step 2

U and A reproduce to the digit. A5 sends no ACK_FREQUENCY frame (the rule it wants is the peer's own, so nothing
changes and the receiver is never asked): A5 and A6 are U, which isolates nothing. A7 (threshold 1, no idle ACK) drops
251 first on the served 750 us row as A1 does: the idle ACK is not its lever (prediction missed). Without the idle ACK
A8 makes the unserved 750 us row's first slow start 186 against 130.

## Step 3 (rule and prediction, committed before its run)

What A1 still asks is the quarter-RTT delay and reordering 3. A9: threshold 1 and the peer's 25 ms (reordering 3);
A10: threshold 1 and reordering 1 (the quarter-RTT delay). The lever is the one whose arm returns the served 750 us
row to 186 first drops; both at 251 names the frame's presence or the pair. Prediction: reordering (A10 at 186): the
first slow start's drops leave gaps, and reordering 3 holds a gap's ACK until three packets pass it.

## Result, step 3

A9 and A10 both drop 251 first on the served 750 us row (every other row as A1): neither the delay nor reordering
alone. By the rule that leaves the pair or the frame's presence.

## Step 4 (rule and prediction, committed before its run)

A11 sends one ACK_FREQUENCY frame asking RFC 9000's own rule (threshold 1, 25 ms, reordering 1) at the first chance,
so the receiver is asked (its idle ACK on) and nothing else changes. If A11 drops 251 the row moves with one frame's
bytes and the asked state, not with any asked value, and its check needs a mode-robust form before the default can
flip; if 186, the delay and reordering together are the lever. Prediction: 251.

## Result, step 4

A11 drops 251 first on the served 750 us row, every other row as U: one frame asking nothing new moves it from 186
(prediction met): asking's first frame costs the row 65 drops whatever it asks. Whether that is the frame's bytes or
the asked state is open (no unasked perturbation was tried), and the check stays as written. Tree restored; release tree rebuilt from HEAD (the executor case passes).

**Holders now:** the threshold on a turn-served receiver (deduced, untraced: a turn whose arrivals fall short of it
holds the ACK to the next turn; asking cuts no ACK frame there; a queued share net of the measured turn, A4, only half
closes it); the served 750 us row's 65 drops from the first frame; and the carried items below.

## Next

1. CI: 47639041061's last job (win-public-checks), 47668094613's macOS lane (the kqueue set's first run),
   47651431097, this push's run.
2. Regression (first priority, rule and bounds first): the 60 Hz note's Next 3 (60 Hz exact at most 114 drops, the
   50 us host's 70 the target, jittered 138; a drain from busy turns between sub-turn stands; S's latch on a jittered
   1 ms host over a 1.5 ms path; H's half-step fall against its steady credit).
3. Rotation: the startup chain's slot, then the coarse host's fair share on a shared bottleneck.
4. ACK_FREQUENCY default: a per-turn trace of the jittered row's ACKs (arrivals a turn against the threshold, the
   ACK's turn), then a threshold rule for a turn-served receiver; the served 750 us row's discriminator (the frame's
   bytes in the same packet without asking, and neighbouring paths under U);
   Prague's creep within 108.5 us; BBR's larger window asking; the grid's `ack_every` arm (an every-second-packet
   reference, a gap's immediate ACK and the asked rule from `quic_ack_request`); a `--ack-frequency` board round; the
   CPU clause at msquic's ACK rate; the late-reported ACK-only mark.
