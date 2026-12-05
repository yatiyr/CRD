# 2026-12-05: NET-PATH, a large send at the dry cut does not find the black hole sooner

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two, following
[the dry-window cut's late black hole](2026-12-05-net-path-dry-cut-black-hole.md). User decision on record
(2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release only; no
cloud machine. **CI:** nothing to fix: 47514834890 and 47526852816 have no failed job and are still running.

**The arm tried.** The 7.3.2 grant held for a datagram above the floor: at a reduction the next packet may pass the
window once, and a canary due then does not shrink it to 1,200 bytes. NewReno's PMTU fall case
(`test_quic_pmtu.cpp:1055`, bound 110 ms, unmoved) reads 114.0 ms against the dry cut's 113.5. One measured round; the
arm is held. Trace (every controlled send, cut and detection) and arm:
`~/cerid-track-c-build/arms/2026-12-05-dry-cut-{large-grant.diff,trace-base.txt,trace-large-grant.txt}`.

**Why one packet cannot do it (traced).** The black-hole rule needs a detection whose oldest large loss left a round
trip (40 ms) after the first one's (about 1399.5 ms; the fall at 1394.3). Flow control stops new data at 1433.9 ms.
The granted 1,500-byte packet leaves at 1439.045 ms, but nothing acknowledged leaves after it until the flight drains
under the window at 1467.77 ms (the 96-loss detection), so its loss is declared at 1507.77 ms in one detection with the
packets of 1433.9 ms: span 34.4 ms, too short. HEAD passes (85 ms) because its cut window (278,022 bytes, over the
flight the first detection left) sends a train at the cut; inferred, not traced on HEAD: its canaries (one after
every three large packets, as the arm's later trains show) come back at about 1479 ms, each acknowledgement a
detection of its own, so the cut's large packets are declared apart from the older ones. Without
the grant the dry cut's first send after it is a 50-byte probe at 1464.045 ms (flight 138,004, window 136,339).

**A recovery that sends under the flight, estimated on paper.** RFC 9937's proportional reduction sends in proportion
to data delivered while the flight exceeds the threshold. Between 1439.045 and 1467.77 ms nothing is delivered (the
black hole drops every large packet and no canary is in flight), so it sends nothing until the flight falls under the
threshold at 1467.77 ms, the arm's own time. It is not built and not added to the standards register.

**Conclusion.** The dry cut finds the black hole late because it sends no train at the cut, and neither a single
granted packet nor a proportional reduction sends one. RFC 7661 section 4.4.1 sets `cwnd = (Max(pipeACK,
LossFlightSize))/2` when the loss is detected, which is the arm's rule, so a variant would have to send under the cut
window for a reason other than congestion. That is a new design, not a third variant. The dry cut stays held; the
row's Remaining keeps it with these facts.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12) and 47526852816. Then the first
   run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434, 1f488206 and c817ec8d (MSVC, ARM64, ASan,
   TSan, tidy).
2. Rotation (next batch): ACK_FREQUENCY on by default with its four connection tests; then the share's remedies, BBR
   (one in three, with a new oracle) and the macOS waits.
3. Bulk gap after it: the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the
   asking row and the held writer. The dry cut returns only with a rule that sends a train at the cut.
4. The startup chain: the in-phase pair under P (which cap, at what drain, whether standing persists); the estimator
   on the jittered 1 ms host; the send-gap turn alone; P with a guarded return; the unit draft, debug, fuzz, interop,
   boards, version 13. Carried: RFC 9002 7.8's rule with the 2196 `Flow` row, b without it; untraced: the 500 us
   jittered row under the old gate, why a cap one datagram short halves 60 Hz, rounding down's 750 us 119.33.
