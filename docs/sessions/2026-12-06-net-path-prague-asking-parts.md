# 2026-12-06: NET-PATH, which part of asking starts Prague's creep earlier

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation slot (ACK_FREQUENCY on by default, the
[Prague cycles note](2026-12-06-net-path-prague-creep-cycles.md)'s Next 3). User decision (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to
fix: 47639041061 has 26 jobs passed and 6 running; 47668094613 and 47651431097 wait in preflight.

## Rule and prediction (committed before the run)

On the L4S step case's path asking keeps the threshold at 1 (the window queues one packet) and changes the delay
(12.8 ms against 25), the reordering threshold (3 against 1), an ACK owed after a smoothed RTT idle, and IMMEDIATE_ACK
at the last data before an idle writer. Arms, one switch each on HEAD's asking run, one process an arm
(`build/track-c-prague-asking-parts.diff`): U unasked; A asking; A1 the receiver ignores ACK_FREQUENCY; A2 its own
25 ms kept; A4 reordering kept at 1; A16 IMMEDIATE_ACK not expedited; A32 no idle ACK; A17 (1 and 16) leaves the
sender's side: frame bytes and the asked delay in its RTT samples and probe timeout (in A1 and A17 the client assumes
12.8 ms against the server's 25, a state neither U nor A has: named, not removed).

First the case's own set reproduces (2 lengths 7 us apart: 1 of 90 unasked, 2 of 88 asking). Set: 32 lengths 3.5 us
apart by seeds 0 to 3, 128 runs an arm; if more than half of U's same-seed neighbours give the same cycles and peak,
7 us apart instead. Unit: the run, paired by (seed, length). Two arms differ when the runs with more tall cycles on one
side, n+ against n-, satisfy |n+ - n-| > 2 sqrt(n+ + n-) (sign test). A component is the lever only when its arm
differs from A and not from U; otherwise inconclusive. If A does not differ from U, and its tall total is within
2 sqrt(sum) of U's, Prague's creep leaves the default's holders (the case's per-arm check stays as written). If A17
differs from U the cause is on the sender's side. If `imm` is 0 in the measured half, no IMMEDIATE_ACK arm can be it.

Prediction: delay and reordering act only on a lone packet or a gap, neither on this lossless, unreordered path at
0.6 ms a datagram: A2, A4 and A32 stay with A. A16 returns to U if IMMEDIATE_ACK is sent in the measured half;
otherwise A17 stays with A (the sender's side).

## Result, step 1 (`build/track-c-p2/`, rows per run)

Reproduced: 1 of 90 unasked, 2 of 88 asking. No same-seed neighbour 3.5 us apart repeats (0 of 124). Tall cycles
of about 1,390 an arm: U 5, A 10, A1 8, A2 2, A4 4, A16 10, A32 0, A17 7. A does not differ from U (10 against 5
runs, 5 under the bound 7.7), so by the rule Prague's creep leaves the default's holders. No ACK_FREQUENCY frame is
sent in the measured half and one IMMEDIATE_ACK a run (the transfer's end): A16 matches A in 107 runs and in every
tall count. By the letter A2 meets the lever test (2 against A's 10, U's 5); A32 differs from both (0), the wrong
direction for a lever. Yet A32 matches A in 53 runs and those hold none of A's 10 tall runs (chance 0.5%): where the
idle ACK never fires asking had no tall cycle.

## Step 2 (rule and prediction, committed before its run)

Trace each idle ACK by end and time, with each cycle's cut and peak (A, one process); arms A64 (idle off at the
client only) and A128 (server only). Prediction: the client's idle fires, acknowledging the server's credit updates
at once (it writes ACKs rarely), and the server's never does in the measured half: A128 matches A in every run and
A64 matches A32 in every run. The idle ACK is a lever, not a perturbation, if A's tall cycles hold a client idle ACK
in a larger share than all of A's cycles do, by the sign test's bound on the counts.

## Result, step 2 (`build/track-c-p3/`; the switches and trace: `build/track-c-prague-asking-parts.diff`)

Prediction met for the ends: the client's idle ACK fires 106 times in the measured half (75 runs; ages 51.4 to
53.1 ms, a credit update just over a smoothed RTT after its last ACK), the server's never; A128 matches A in all 128
runs, A64 matches A32 in all 128. It is not a lever: of 1,397 cycles 90 hold a client idle ACK (6.4%), and none of
A's 10 tall cycles does (expected 0.64, bound 2.2). It perturbs a run's trajectory (an ACK-only datagram at a
different instant), as a 3.5 us longer path does; no tall cycle follows it inside the cycle. Engine unchanged; tree
restored.

## Step 3 (rule and prediction, committed before its run)

Steps 1 and 2 over-read. Step 1's non-difference is a weak test: asking ran about twice unasked in every set (2 against
7 on the earlier two, 5 against 10 here), and A32 differs from A by step 1's own rule. Step 2 only cleared the idle ACK
inside a cycle: in the 75 runs where it fires it also fires in the first half (untraced), and 4 of the 5 tall cycles in
runs with a measured-half idle ACK come before it. That the trigger is a credit update leaving as an ACK-only datagram
is inferred, not traced. Fresh set: 128 lengths, +110 to +554.5 us 3.5 us apart, by seeds 0 to 3 (512 runs an arm),
arms U, A and A64, neighbour check repeated. If 2:1 is real, about 20 against 40 tall cycles, which the sign test
detects (20 over a bound of 15.5). Rule: if A differs from U, the creep stays a holder, and the client's idle ACK is
its cause when A64 differs from A and not from U. The creep leaves the holders only if A differs from U neither on
this set nor on every distinct run pooled (the earlier sets, step 1 and this, by their totals).

## Result, step 3 (`build/track-c-p4/`)

No neighbour repeats (0 of 508). Tall cycles: U 0 of 5,259, A 1 of 5,215, A64 1 of 5,228 (A64 matches A run by
run); the largest data peak 3,975 unasked, 4,007 asking. The 2:1 premise does not carry to these lengths: past
+110 us the creep almost never reaches twice the step in either arm. Pooled over every distinct run asking has 16
against unasked's 6 (bound 9.4): they differ, so by the rule Prague's creep stays a holder, its tall cycles all on
paths within 108.5 us of the case's. The client's idle ACK is not named: on the short set removing it gives 0
(below unasked's 5), here it changes nothing. Step 1's "leaves the holders" is withdrawn. Tree restored; release
tree rebuilt from HEAD.

## Next

1. CI: 47639041061's last 6 jobs, 47668094613's macOS lane (the kqueue set's first run), 47651431097.
2. ACK_FREQUENCY default, what still holds it: Prague's creep on paths within 108.5 us of the case's (traced per
   cycle there: the idle ACK's trigger and datagram, which step 1's A2 and A32 moved below unasked); BBR's larger
   window asking; the grid's `ack_every` arm; a `--ack-frequency` board round; the CPU clause at msquic's ACK rate;
   the late-reported ACK-only mark traced.
3. Regression (first priority next): every item of the [drain note](2026-12-06-net-path-drain-nearest.md)'s Next 3.
