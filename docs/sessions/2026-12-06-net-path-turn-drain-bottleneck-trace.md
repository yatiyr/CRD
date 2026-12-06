# 2026-12-06: NET-PATH, the turn drain held against the bottleneck: idle turns unstamped, a dry tail stamped

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of the
[full-stamp note](2026-12-06-net-path-receive-ts-full-held.md). User decision (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine.
**No engine code landed; version 13's regression is still live on main.**

**CI.** Complete run 47637874725 (8b9d163c, `-k 0`) failed on macOS with six sign-conversion sites only: quic_header.cpp
287, ingress_fixture.hpp 128 (28 units), test_ingress.cpp 165 and 1066 (through the fixture's helper),
test_quic_connection.cpp 668, fuzz_admission.cpp 606. 33110b88 covers them all; 47639041061 holds it, still queued.

**Method.** Each ACK instant TurnDrain closed (bytes, head, head over base, verdict, counted) was joined to the
simulated bottleneck's departures (client to server, matched by send time and packet number): the link bytes between
the instants' last departures, the link's idle time there, the true queue each head found.

- **Unstamped (HEAD), jittered 1 ms host, 2 ms fits row:** 221 of 314 heads were judged standing with a true queue
  under half a turn (at most 9,910 bytes at a counted head); 187 of 211 counted instants idled the link, 414 us on
  average. Heads sit 1 or 2 turns over the base: each end's wait for its turn is 0 or a whole turn on these paths.
  2 ms 1 MiB, 3 ms fits and 3 ms 1 MiB read the same (180, 236, 238 idle counted instants).
- **The first lesson's sample** is 5 x 64,768 + 117,760 + 76,544 + 129,536 = 8 x 80,960: mostly one-train turns
  sent at the earlier cap, then held against the doubled train (129,536). That cause is apart from the waits: a
  sample sent at trains no longer than its lesson may prove nothing.
- **Stamped (st1, every packet stamped):** the verdict holds (29 true, 2 false; no counted instant idles), but the
  turn in which the queue runs dry is counted: a head's queue proves the link busy before it, not after. On the
  exact 2 ms row that instant carries 61,733 bytes (its coverage 493 us) and the link then idles 1,509 us; the means
  read 117,195 to 117,233 (7 x 125,120 + 61,733); the jittered rows' spread 115,493 to 180,002.
- **Offline, the same instants:** counting an instant only once the next instant's head stood a whole turn reads the
  exact row's 125,054 (unstamped) and 125,120 (stamped). Weighting by gaps (arm G) does not help: stamped 102,479 to
  125,011.

**Arm N** (that rule, closed loop): stamped, the exact rows rise to 120.0, 120.2, 118.3 and 114.5 MB/s (HEAD 111.7,
117.3, 118.2, 109.6) and the jittered 2 ms fits row to 119.8 (bound 99.3, 0 drops), but 2 ms 1 MiB 99.4 (65 drops),
3 ms fits 95.4 (50 drops, 2 reductions, against the unarmed stamped run's 5 and 1), 3 ms 1 MiB 85.9 (48) and the kept
1 ms fits row 104.2 miss. 2 ms 1 MiB and 3 ms 1 MiB match the unarmed stamped run; whether their drops fall in the
first slow start is untested (the probe printed no `first`). Unstamped, N reads 80.9 to 88.1 on the jittered rows and
drops the exact 2 ms rows (111.7 to 103.4, 117.3 to 106.1): this rule does not fix the idle turns.
Held: `build/track-c-next-proof-held.diff` (the stamp arms, the trace, arm N, the probe `CRD_TRACE_ROW`).

## Next

1. CI: 47639041061's macOS lane (crd-net's link and first tests; read the fine-wait times), then 47635552720
   (61c45b5a onward: MSVC, clang-cl, ARM64, ASan). Fix every red first.
2. Rotation (its turn): the 750/500 us hosts' first slow start, arm D on arrival times.
3. The regression, traced with `build/an15.py` and `build/off15.py` (n15/n16 traces under `~/cerid-track-c-build`):
   where the stamped rows' drops fall (print `first`; 2 ms 1 MiB, 3 ms, and arm N's 3 ms fits 50); the 1 ms fits row
   at 104.2; whether a sample sent at trains no longer than its lesson can teach at all; then the turn-wait bound
   for a peer without the extension, its own item. Arm N lands only if both configurations pass.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
