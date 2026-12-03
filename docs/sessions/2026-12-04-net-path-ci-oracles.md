# 2026-12-04: NET-PATH, two hosted-CI failures traced to oracles that over-claimed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND
GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-public-checks); no cloud machine.

**CI first:** 47176114382 (96cd2090) failed linux-gcc-public-checks on two tests; 47013202456 (9ec54859) failed
win-asan on `crd-net-stream-poll-set` (Next 1). No later complete run.

## picoquic Prague ramp: "Cerid reported none of the CE it read"

The relay marked 1 datagram toward the Cerid client; Cerid's ACK frames counted 13,785 of the 13,793 forwarded, CE 0.
A mark among the last eight, or on a long-header datagram (counted in its own space), is never reported. The relay now
records each mark's place among the short-header datagrams forwarded (`Relay.marks_read`), and the case holds Cerid
to every mark its last counts reached (counted less the long-header datagrams). Every Prague AQM row reaches all its
marks (29/29, 116/116, 31/31, 660/660, 615/615, 589/589). Tooth: CE counted as ECT(1) fails all six rows ("reported
0 of the 16 CE its 12330 counts reached", up to 0 of 11,852). ngtcp2 (302.7 s) and picoquic (148.9 s) CTests pass.

## Board bursts: "the server took 0.50 allocations per burst 300 ms apart"

Reproduced 2 in 18 with six boards at once. Both ends' three probe timeouts printed per row: the client stays at 79 ms,
the server reaches 150 to 277 ms (a late delayed ACK's sample), and both failures were at 277.1 ms: 300 ms did not pass
the server's trim. Each end now reports, per burst after the second, `trimmed`, `due` (idle since its exchange ended
at least twice three probe timeouts: its last ack-eliciting packet follows that end by at most the peer's delayed ACK
and a round trip, which the probe timeout holds) and `missed` (due but untrimmed, held at 0 in every run); the short
gap holds both ends untrimmed; the long gap needs a due burst at each end within three runs and an allocation per
trimmed burst. Contended: 80 rows, 0 missed, 8 with a server burst not due (trimmed anyway). Tooth: the trim disabled
fails "the client began 2 of the 2 bursts its idle trim was due for untrimmed". After both: every relay user's
interop CTest (picoquic, msquic, HTTP/3, QMux, WebTransport), the board check and the `crd-check*`/`crd-no-*`
guards pass (27 of 27); LLVM 22 tidy is clean on the board program.

## Next

1. win-asan `crd-net-stream-poll-set` (47013202456): the fourth shortest of 16 fine waits (300 us) took 1,433,300 ns
   against 1 ms; 47025202916 and 47176114382 passed it. Trace whether the host's own high-resolution timer was as slow
   in that run (an interleaved bare-timer reference) before any change to the bound.
2. The two LEO handover comparisons over every seed, then the bulk gap against msquic (previous note's items).
