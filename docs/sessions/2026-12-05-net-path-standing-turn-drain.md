# 2026-12-05: NET-PATH, a turn drain read while a queue stands, held on three single reds

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[turn-drain gate note](2026-12-05-net-path-turn-drain-gate.md)'s item 2). User decision on record (2026-11-01): "I
WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release only; no cloud machine; no
engine change. **CI:** nothing to fix: 47510340585 (a74fa84b) passed; 47514834890 and 47526852816 have no failed job.

**Estimator (traced, unbiased).** A train head waits behind none of its own train, so its RTT over the least head
RTT since the turn was measured (not HyStart's round minimum, which stops with slow start, nor the handshake's 109 us)
reads the standing queue: 750 us host base 1.5 ms, standing at 2.25 ms; served jittered 60 Hz base 31.8 ms, heads
within 3 ms until a real queue (50 ms). Over 8 turns standing at both ends of each gap, bytes over gaps read 124.87 to
125.14 MB/s on the 125 MB/s link (the largest single turn read 239.6). Arms in one binary; rows are rate MB/s, drops:

| arm | 750 us | 1 ms jit. | 60 Hz | 60 Hz served jit. | grid (400 rows) | two in-phase 1 ms, 20 ms path |
| --- | --- | --- | --- | --- | --- | --- |
| version 12 | 120.24, 339 | 118.82, 53 | 11.90, 218 | 11.97, 172 | - | use 97.4% |
| A: cap to drain (mean ack gap) | 120.37, 186 | 117.26, 0 | 11.93, 115 | 11.96, 140 | 2 rows more drops | - |
| P: A + proven when sent | 120.37, 186 | 117.26, 0 | 11.93, 115 | 11.96, 140 | clean | use 81.1% (NewReno) |
| D: P + send-gap turn + return | 120.39, 186 | 115.75, 0 | 12.04, 193 | 11.97, 172 | 2 rows more drops | 97.4% |
| E: P + return | 120.39, 186 | 118.21, 0 | 11.93, 115 | 11.16, 155 | 1 row -2.4% | 97.4% |

750 us: first slow start 186 against the 50 us host's 194 (target met in every arm), 2 reductions to 0. P's grid gains:
1 Gbit/s 1 ms turn rows 87.2 to 99.3% share, reductions 50 to 1. **A's two red rows** (20 ms, 256 KiB): the lesson
reset the proven length, so a loss of a packet sent before it read as a probe's; judged by the length proven when it
left (P) both rows are clean. **P's red:** beside another in-phase 1 ms flow the estimator reads its own share, and the
cap pins there (NewReno link use 97.4 to 81.1%). Returning to the pre-lesson length once no queue stands (D, E) keeps
the use but costs the jittered served 60 Hz row 6.7% (E fails its 90% check) or the jittered 1 ms row 2.6% (D).
B (a loss while a queue stands is congestion) failed 8 `[net]` assertions; C (one drain round at drain x base/head) 9,
and E 1 (the 60 Hz check); A, P and D pass all 1,087 `[net]` cases. Diffs in `~/cerid-track-c-build/arms/`:
`2026-12-05-v13-standing-drain-arms-abc-and-trace.diff`, `...-turn-drain-relabel-ceiling-arms-de.diff` (P is it
with `CRD_ACKGAP=1` and no ceiling lines), `...-turn-drain-unit-draft.cpp` (unit case draft, unrun).

## Next

1. CI: 47514834890, 47526852816 and the first run holding 1f488206 and c817ec8d (MSVC, ARM64, ASan, TSan, tidy).
2. This chain (next rotation slot on it): P with a shared-link guard: a cap the lesson set returns only when the
   drain it measured rises or its standing ends for a round, not at once; prove on the in-phase pair, the jittered
   served 60 Hz and 1 ms rows and the grid, then the unit draft, debug, fuzz, interop and boards, and land version 13.
3. Rotation next: ACK_FREQUENCY on by default; then the share's remedies, BBR (one in three, a new oracle), macOS
   waits.
4. Bulk gap (carried whole): the dry-window cut against PMTU 1055; the discriminator; the step (five cases,
   `fuzz_quic_stream`, PMTU one-end 1114); the GRO blast loss; the drain-excuse note's Next 4, the 4-turn ramp after a
   stall, single-datagram loss, the served 60 Hz rows' RTT, the asking row and the held writer.
