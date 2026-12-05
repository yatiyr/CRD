# 2026-12-05: NET-PATH, a real-time controller's path asks for RFC 9000's acknowledgements

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (ACK_FREQUENCY on by default). User decision
on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and
debug only; no cloud machine. **CI:** nothing to fix: 47514834890 and 47526852816 have no failed job, still running.

**Both ends asking** (`bulk_config` forced on by an environment variable, not committed), `test_quic_congestion.cpp`:
55 of 59 at HEAD, 56 with the rule below. The executor case and the 2 s LEO cases now pass. The acknowledgement
frequency case's own unasked arms fail only because the arm cannot switch them off.

**SCReAM and GCC (fixed).** Asking for a quarter window cut SCReAM's ACKs from 5,973 to 1,210-1,521. Its blind arms
then overflowed 41 to 59 datagrams, against 22 to 24. GCC's ACK count barely moved (5,912 against 5,968), yet seed 0's
blind run took 23.4 s against 15.3. Each field was put back to RFC 9000's rule on its own:
- threshold back to one: SCReAM matches HEAD, but GCC still takes 19.4 s;
- delay back to the peer's 25 ms: GCC still takes 16.9 to 17.1 s on three seeds;
- reordering threshold back to one: GCC still takes 16.9 to 17.5 s;
- no IMMEDIATE_ACK: GCC still takes 22.3 s;
- threshold and reordering back together: GCC still takes 17.0 and 17.1 s on two seeds;
- all three back: identical to HEAD.

**Landed.** `congestion_real_time` (SCReAM v2, GCC); `wanted_ack_request` takes each sending path's own request, the
tightest of each field, and a real-time path's is `peer_ack_rule()` (RFC 9000's, also the rule held until asked). The
algebra for every other path is unchanged (the minimum of monotone outputs equals the output of the minimum inputs).
Tests: a SCReAM and a GCC sender asking at 20 Mbit/s and 50 ms ask nothing and keep the server's rule. A CUBIC sender
that asked, swapped live to either, asks for the rule again: threshold 1, reordering 1, 25 ms. The SCReAM/GCC handover
case's blind runs with both ends asking are equal to not asking in elapsed time, reductions, bytes after, least target
and overflows. With the rule disabled these checks failed 49 times (two cases). Release: all 1,310 crd-net-tests cases
(8 skipped). Debug: the connection, recovery and ack-frequency cases.

**Still red asking, read but not closed.**
- Prague's L4S step, seed 0 of four trajectories (the seed only matters modulo 4): the data queue reaches 4,168 bytes,
  against a 4,000 bound and HEAD's 3,542. In both arms each pair's first datagram finds 3,040 bytes. The second creeps
  about 100 bytes a pair until the marks' cut: 6 pairs when asking, 4 at HEAD. Putting any one field back lands 3,577
  to 4,176; all three back is HEAD's. What delays the cut is not traced.
- 15 s LEO case: `taken` adds both directions. CUBIC's lost ACK datagrams fall from 33-34 to 7-9. CUBIC's own data
  taken also falls, from 58-60 to 43-55, and the aware arm keeps 39 where 40 are asserted. That fall is not traced.
Arms: `~/cerid-track-c-build/arms/2026-12-05-ack-frequency-default-arms{,-2}.diff` in WSL.

## Next

1. CI: 47514834890 (TSan ring case, public-checks board time, win-debug-scalar DX12) and 47526852816. Then the first
   run holding 1acc2e99, bbf7b95e, a74fa84b, 3d497002, 1c6a0ed2, c0b70434, 1f488206 and c817ec8d.
2. ACK_FREQUENCY default (next rotation slot): trace the client's sends in one LEO outage in both arms (CUBIC's data
   taken). Trace what delays Prague's cut on trajectory 0. Restate either check only after showing that the new check
   fails. Then: an explicit off for the acknowledgement frequency case, the grid's `ack_every` arm, a release board
   round with `--ack-frequency`, and the CPU clause at msquic's ACK rate.
3. Bulk gap (next two batches): the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end 1114); the
   drain-excuse note's Next 4; the 4-turn ramp after a stall; single-datagram loss; the served 60 Hz rows' RTT; the
   asking row and the held writer; the dry cut's small acknowledged datagram after the grant.
4. Startup chain and the rest of the rotation, carried whole from the
   [dry-cut grant note](2026-12-05-net-path-dry-cut-grant.md)'s items 2 and 4: the share's remedies, BBR (one in
   three, with a new oracle), the macOS waits.
