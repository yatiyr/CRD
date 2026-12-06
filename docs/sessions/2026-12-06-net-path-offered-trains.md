# 2026-12-06: NET-PATH, the turn drain's lesson against the trains it acknowledged

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[drain edges note](2026-12-06-net-path-drain-edges-traced.md)). User decisions (2026-11-01): "approve the downloads we
need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine.

**CI:** nothing to fix. 47639041061's macOS lane passed 1,689 of 1,689 on Apple Clang, crd-net's first tests there,
with the three fine-wait cases (TcpPoller, TCP socket, UDP socket and set: 0.30, 0.37 and 0.36 s per process, the
bound inside each) and the CE train case. 47651431097 (c03aba57) is queued and holds version 16 (a48f31604): the last
note's "every push run since was cancelled" was wrong.

**What separates a fake lesson from a real one** (HEAD's `CRD_DRAIN` traces). On the jittered 3 ms path the counted
instants read the sender's own trains: 64,768 a turn (129,536 where one instant took two) before the first lesson,
83,904 to 86,848 against a cap of 85,376 to 86,848 before the second; the link idled on 200 of 204 turns. On the exact
2 ms path they read 125,120, the link's turn, against trains of 160,448. A sample the sender limited is a lower bound
(as BBR's delivery-rate estimation keeps an application-limited sample, draft-ietf-ccwg-bbr) and cannot cut a cap; the 3 ms rows with
no lesson already meet their gates (version 12: 113.4 and 106.9 MB/s, no drop, against 101.0 and 89.6).

**The cap band (Next 2a), one sentence:** on the rows whose window fits, the sender is held by credit (the 125,000 pin's
3 ms jittered trace: `cred 0` and an empty queue for 3 to 4 turns in every 14), so the rate past the link is set by the
credit loop's phase and the non-monotone band is that resonance, not a lesson's value.

**Rules, committed before the runs (held switch `CRD_ARM`):**

- Arm E: an ACK instant counts only when the heads before it, at it and at the next instant stood (the queue outlasted
  the turn). Offline replay over HEAD's traces: exact 2 ms fits reads 125,103 (HEAD 109,239), the lesson 123,648 at
  the same instant; jittered 3 ms fits' first lesson 86,848 (HEAD 78,016).
- Arm O: each counted instant also records the longest train end it acknowledged (`train + bytes`); a lesson above a
  send quantum is taught only when the counted instants' mean is under 7/8 of those trains' mean (a train split at
  either end of the 8 gaps moves the mean at most one train over them). The quantum lesson of version 16 is unchanged.

**Predictions:** E: exact 2 ms fits 116 to 120.4 MB/s (the pins of 120,000 and 125,000) against 111.7, 2 ms 1 MiB at
or over 117.3; jittered 3 ms rows within 3 MB/s of HEAD (82.1, 81.8), failing. E+O: jittered 3 ms rows as version 12
(113.4, 106.9, no drop); exact 2 ms as E; the 750 us first slow start still taught (trains 129,536 against 93,750,
0.72); the jittered 1 ms rows (118.9, 117.3, no drop) are the risk: if their lessons are sender-limited they read as
arm S (100.6; 53 drops) and the arm is held.

**Results** (HEAD reproduces to the digit; MB/s, drops where any). Rows: exact 2 ms fits, 2 ms 1 MiB, then jittered
2 ms fits, 2 ms 1 MiB, 3 ms fits, 3 ms 1 MiB (gates 99.3, 105.1, 101.0, 89.6), then the kept jittered 1 ms rows.
Exact 3 ms rows read 118.2 and 109.6 on every arm.

| arm | exact 2 ms | jittered 2 and 3 ms | jittered 1 ms |
|---|---|---|---|
| HEAD | 111.7 (67), 117.3 (18) | 91.8, 90.4, 82.1, 81.8 | 118.9, 117.3 |
| E | 103.3 (67), 106.1 (18) | 85.2, 82.7, 84.4, 84.5 | 108.9, 118.9 (15) |
| E+O | 103.3 (67), 106.1 (18) | **99.8, 103.2, 116.1, 107.1** | 104.2, 118.8 (53) |
| O | 111.7 (67), 117.3 (18) | 113.8 (69), 100.8, **116.1, 106.4** | 108.0, 118.8 (53) |

**Both missed; held** (`build/track-c-offered-trains-held.diff`). E's prediction failed on its own terms: the exact
2 ms lesson read 123,648 as replayed, but at turn_most the cap is whole and stops growing, and a credit-bound turn
skipped every 11 left 103.3 where HEAD's 108,928 probed up to 111.7. O did what it was built for on the 3 ms rows
(no lesson: 116.1 and 106.4 against gates 101.0 and 89.6, no drop) and left both exact rows as HEAD. It fails on the
1 ms rows: their only lesson (107,456 at 1069 ms, from instants bunching two turns, 245,824 bytes, against trains of
64,768 to 129,536: offered 70,656) is itself a sender-limited under-read, yet it is what ends their first slow start
before the queue overflows; under O the window that fits learns 46 ms later at 163,392 (108.0) and 1 MiB never (53 drops). A lesson thus
does two jobs: end slow start early, and set the cap; the 1 ms rows need the first, the 3 ms rows refuse the second.

## Next

1. CI: 47651431097 and 47656330884 (version 16's first hosted runs). Fix every red first.
2. The regression, rule first: pin the jittered 1 ms rows' cap at 110,000 to 130,000 from their HEAD lesson instant
   (is an early lesson at the link's value enough there?); then arm O with a sender-limited reading ending slow start
   at the link's delivery-rate turn instead of cutting the cap; the stamped 1 ms row and turn-wait bound after.
3. Rotation: ACK_FREQUENCY default (Prague's earlier creep asking, BBR's window, `ack_every`, a late mark's datagram,
   a board round, the CPU clause); then the version 13 note's Next 3.
4. macOS (green now): the stream host's kqueue ready set; an entry of no interest woken by its hang-up.
5. Carried: the cap band's credit resonance on the fits rows (2a); a standing-queue proof jittered turns cannot fake;
   the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host
   interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
