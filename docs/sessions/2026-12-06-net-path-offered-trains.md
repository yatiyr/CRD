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
