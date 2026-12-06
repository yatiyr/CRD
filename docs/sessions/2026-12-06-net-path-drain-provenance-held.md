# 2026-12-06: NET-PATH, a drain sample's provenance held against the lessons the exact rows keep

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[version 16 note](2026-12-06-net-path-sub-train-past-waits.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed;
version 13's regression is still live on main.** **CI:** nothing to fix: 47639041061 (macOS) and 47643686865 are
queued, 47635552720 has 4 jobs running and none failed, 47647359664 (version 16) is pending.

**Arms off:** the stamp diff ported onto version 16 (stamping and the answer time opt-in) reads HEAD on every row
with a recorded value: jittered 1 ms host 91.8, 90.4, 82.1, 81.8 MB/s (2 ms fits, 2 ms 1 MiB, 3 ms fits, 3 ms 1 MiB),
1 ms 118.9 and 117.3; exact 2 and 3 ms rows; first slow starts 132 and 47 (500 us), 186 and 130 (750 us), 194 (50 us).

**Stamped** (socket stamps, answer time) the four jittered rows drop nothing; they miss on rate alone (87.7, 87.8,
90.4, 80.2; arm N 99.5, 102.2, 95.6, 83.9); 1 ms fits 105.5, arm N 101.5 (104.2 before). The earlier arm N figures
(120.0 and up; 65, 50, 48 drops) reproduce in neither stamp form. Stamps move version 16's rows: unarmed, the 750 us
host falls to 97.0 MB/s; arm N takes the served 500 us row from 132 to 207.

**Provenance, offline** (`build/prov16.py`, HEAD's traces): a sample's ACK instants span its trains' sending turns
plus the queue they added. Outrun samples read 3 and 4 turns more (750 us 3; 500 us 2.00, then 3 and 4); all others
2.09 or less. The 2 ms lesson's sample (80,960) read 1.04: eight of its nine turns sent one train (64,768). No bound
separates cleanly: 2 admits jittered samples at 2.01 to 2.09, 2.5 misses the 500 us hosts' first. The script
flagged at 2; arm P took 2.5 (half a turn past both ends' waits) after HEAD's spread was read.

**Arm P** (a drain above a quantum is set only by a sample spanning 2.5 turns more than its sending; any other only
raises it). The coarse rows read identical; jittered 98.2, 99.6, 113.4, 106.9 (drops 69, 69, 0, 0). But the lessons
the exact rows and the 1 ms path keep come from unproven samples: 2 ms fits 111.7 to 103.3, 2 ms 1 MiB 117.3 to
106.1, 1 ms jittered fits 118.9 to 104.0, 1 ms fits 108.8 to 105.3. Held. The kept 1 ms lesson read 107,824 from
instants each acknowledging about 1.5 half-train turns: ACK bunching, not the link. In eight instants the span test
needs trains about 1.45 times the drain, so it cannot fire while trains grow a datagram a round.
Held diff: `build/track-c-drain-provenance-held.diff` (stamp arms, arm P, the probe `CRD_TRACE_ROW=T750s`).

## Next

1. CI: 47639041061's macOS lane (Apple Clang's first crd-net tests; fine-wait times), 47635552720, the first run
   holding a48f31604 (version 16). Fix every red first.
2. The regression: unlike arm G (gap-weighted means of the same instants), the link's rate over spans a standing
   queue proves busy at both ends; a stamped `past_waits` bound before any stamp arm; the stamped 1 ms fits row;
   the turn-wait bound for a peer without the extension (also version 16's coarser peer).
3. Rotation after it: ACK_FREQUENCY on by default with its four connection tests; then the version 13 note's Next 3.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
