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

**Why one packet is not enough (traced).** The black-hole rule needs a detection whose oldest large loss left a
round trip (40 ms) after the first detection's oldest, at about 1395.3 ms (the fall at 1394.3; 1429.699 less the
later span of 34.434). The last large send before the cut is at 1433.897 ms. The granted 1,500-byte packet leaves at
1439.045 ms; nothing that is acknowledged leaves after it until the flight drains under the window at 1467.77 ms, so
its loss is declared at 1507.77 ms in one detection with the large packet of 1429.699 ms: span 34.4 ms. HEAD (85 ms)
cuts to 278,022 bytes, over the flight left, and sends a train at the cut; that its canaries' acknowledgements split
the cut's losses into detections of their own is inferred, not traced on HEAD. Without the grant the arm's first send
after the cut is a 50-byte packet at 1464.045 ms (flight 138,004, window 136,339).

**RFC 9937's proportional reduction, estimated, not built.** Small packets of 42 to 716 bytes left between 1395.2 and
1427.8 ms and are delivered in the gap; at the cut's ratio (136,339 over 272,679) they earn a few hundred bytes, under
one datagram, until the flight falls under the threshold at 1467.77 ms, the arm's own time. Not in the standards
register. RFC 7661 section 4.4.1 (read through a summariser) cuts to max(pipeACK, LossFlightSize)/2 at detection,
the arm's rule. The dry cut stays held until something acknowledged leaves after a large send at the cut.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12) and 47526852816. Then the first
   run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434, 1f488206 and c817ec8d (MSVC, ARM64, ASan,
   TSan, tidy).
2. Rotation (next batch): ACK_FREQUENCY on by default with its four connection tests; then the share's remedies, BBR
   (one in three, with a new oracle) and the macOS waits.
3. Bulk gap after it: the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the
   asking row and the held writer. Dry cut candidate, unmeasured: one small acknowledged datagram after the grant.
4. The startup chain: the in-phase pair under P (which cap, at what drain, whether standing persists); the estimator
   on the jittered 1 ms host; the send-gap turn alone; P with a guarded return; the unit draft, debug, fuzz, interop,
   boards, version 13. Carried: RFC 9002 7.8's rule with the 2196 `Flow` row, b without it; untraced: the 500 us
   jittered row under the old gate, why a cap one datagram short halves 60 Hz, rounding down's 750 us 119.33.
