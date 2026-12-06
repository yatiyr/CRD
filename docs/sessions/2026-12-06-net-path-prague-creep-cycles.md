# 2026-12-06: NET-PATH, Prague's L4S step checked per cycle in both ACK arms

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY by default, the
[dark tie note](2026-12-06-net-path-dark-tie-carried.md)'s Next 3). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug; no cloud machine; no engine
change. **CI:** nothing to fix: 47635552720 has 2 Windows jobs running, none failed; 47639041061 (macOS) and
47643686865 are queued; every push run since a48f31604 (version 16) was cancelled, so none has run it yet.

**Finding** (`build/track-c-prague-creep-trace.diff`, `-flight-trace.diff`). The seeds repeat every four. On 8 path
lengths (+0 to +49 us) by 4 seeds the largest queue data found is 3,542 to 4,168 bytes unasked, 3,472 to 4,238
asking; 4,000 fails unasked HEAD at +7 us, seed 1. Pairs arrive together, the second marked; once the window grows a
datagram they arrive singly and the queue creeps about 100 bytes a pair to the cut, flight held at the 72-datagram
window (at most 461 bytes short): the queue gains what leaves the pipe, no pacer past the window. That run's 4,168
and asking seed 0's are one 11-pair creep, to the byte.

**Restated.** Read before the rule: both arms' run maxima on both path lengths, and every cycle's peak and
cut-to-mark time of three runs (two unasked, one asking). The case runs seeds 0 to 3 on the 50 ms path and one 7 us
longer, unasked and both asking (16 runs; 4 s release and debug), and checks each cut within the least RTT plus the
step, three datagrams and a pair of its cycle's first mark (55.3 ms), and per arm at most one cycle in four past
twice the step. The first mark moved from any datagram to a data datagram after both arms were read with it (53.0
asking here, 55.2 unasked on the fresh set below); the bound did not move. An ACK-only mark reported with the next
ACK owed is inferred, not traced. HEAD: 51.5 to 51.7 ms both arms; 1 of 90 and 2 of 88 cycles, about 20 times under
the bound. Teeth (`-mutant-late.diff`, `-mutant-increase.diff`): a round-late answer 103.8 to 104.5 ms, 16 of 16 and
42 of 53 cycles; twice the additive increase 40 of 92 and 42 of 90 (responses pass). A run's maximum keeps only the
bound of the step and three datagrams (6,416); the 4,000 failed HEAD at +7 us.

**Arms compared, rule written and committed (8d5bb07f) before the run:** the case's runs over 8 path lengths it
does not hold (+3 to +52 us, 7 apart), 32 runs an arm. Asking clears the creep if its cycles past twice the step are
at most unasked's plus 3 and its slowest answer at most unasked's plus one pair (1.472 ms). Result: 5 of 354 against
1 of 358, so it does not; answers 51.8 against 51.8 ms pass. Across both sets asking runs 7 of 442 such cycles
against 2 of 448: the default stays off for it.

## Next

1. CI: 47639041061's macOS lane (Apple Clang's first crd-net tests; fine-wait times), 47635552720, then the first
   finished run holding a48f31604 (this push's or the next schedule's). Fix every red first.
2. The regression: why exact 2 ms fits loses rate under a cap past the link with no loss (link idle per turn, flight
   against window at caps 108,928 and 132,480); a cap at what the longest recent turn drains (prediction first); the
   link's rate over a proven-busy span; the stamped 1 ms fits row (105.5 against 118.9); a stamped `past_waits` bound;
   the turn-wait bound for a peer without the extension (version 16's coarser peer).
3. ACK_FREQUENCY default: why asking starts Prague's creep earlier (7 of 442 cycles past twice the step against 2 of
   448; the asked delay and reordering threshold per cycle); BBR's larger window asking; the grid's `ack_every` arm;
   a late-reported mark's datagram traced (size, frames); a `--ack-frequency` board round; the CPU clause at
   msquic's ACK rate. Then the version 13 note's Next 3.
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
