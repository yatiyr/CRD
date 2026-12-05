# 2026-12-06: NET-PATH, the asking case's lowering count is set from HEAD again

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch two of two (the
[tuned-windows note](2026-12-06-net-path-ask-row-tuned-windows.md)'s Next 2). User decision on record (2026-11-01):
"I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release and debug; no cloud
machine. **CI:** nothing to fix: 47548015040 has no failed job, 2 still running; 47569139330 (b05375d3) is pending.

**The fault corrected.** 30f4f2a0 first wrote the restated count at 4 and set it to `lowered >= 3U` after the held
written-ACK arm read 3: a bound fitted to a candidate. It is `lowered >= 4U` again, set from HEAD and the mechanism
alone, and the test's comment no longer justifies itself by the arm.

**HEAD's value, measured before the bound.** HEAD with the scratch offset hook applied to every path (exe
`~/cerid-track-c-build/x-c1h/t`), drop-tail buffer moved -1,472 to +1,472 bytes in 368-byte steps on all three
geometries: the same four asked runs lower at all nine offsets, the 4 ms `on` run 31 to 15 (5,343 to 5,359 datagrams
below peak), the 4 ms lost run 7 to 3 for 54 datagrams, the 50 ms lost run 7 to 3 twice and the 100 ms lost run 3 to 1
(215 each); the 50 ms and 100 ms `on` runs never lower. The committed case reads 4 in release and debug.

**Teeth for the step from 4 to 3 (release).** A client that never asks below 3 once it has asked 3 or more (not
for real-time controllers) removes only the 100 ms lost run's 3 to 1: the case fails `lowered >= 4U` with 3 >= 4 and
nothing else (1 of 1,099,347 assertions). Two other mutations were tried and rejected as teeth because they fail
other checks: re-asking at most every two smoothed RTTs (the 50 ms path's delay and quarter-ACK checks), and the same
floor applied to real-time controllers (the swap section's RFC 9000 rule). HEAD with the edit passes release and
debug; the 19 guard CTests pass in debug.

**The written-ACK arm** stays held: it read 3 in the last batch (not rerun here), besides the executor's jittered
row, the repair row and SCReAM's handover margin.

**HEAD's 787 ACKs, first trace** (one scratch build, `x-c6h`, 100 ms asking run): 16 MiB windows from the start
against the tuned ones, 787 against 716 server ACK frames over 5,881 against 5,933 client datagrams, immediates 1
against 2, both 1 to 3 at datagram 838 or 839, but 3 to 31 at 1,499 against 1,419: the larger ask comes 80
datagrams later. Which trigger (threshold, delay timer, ride, reordering) sends the other ACKs is not yet split.

## Next

1. CI: 47548015040's last jobs; the first finished run holding 30f4f2a0 and fa462250 (MSVC, ARM64, clang,
   ASan, TSan, tidy): the bound has no margin.
2. Rotation slot (two bulk-gap batches done; the last rotation went to ACK_FREQUENCY): the startup chain, as the ACK
   default note's Next 5.
3. Bulk gap, causes first (the arm's reds, each check restated only by a rule fixed from HEAD before the arm is read):
   the executor's jittered fall (the credit loop at the turns) and its fits row; the repair row's geometry; SCReAM's
   low mode (the event the blind run's 52 KB skips); HEAD's 787 ACKs under windows that never bind (split the ACKs
   by trigger; why the 31 ask comes 80 datagrams later); the arm's missing 4 ms lost dip (it read 3 last batch).
   Then the arm with fuzz, debug, public-checks, tidy, the split link and loopback boards; the flag deleted; a lost-report case only the ride repairs. `immediates` at padding 40 (control) stays listed.
4. Carried bulk gap: the shimmed `Link.check` and netem's coalesced pair; the split link's 0 to 2 reductions; 64 KiB
   server sleeps; the 622-cycle send; the discriminator; the step (five cases, `fuzz_quic_stream`, PMTU one-end
   1114); drain-excuse Next 4; the 4-turn ramp; single-datagram loss; the served 60 Hz RTT.
5. ACK_FREQUENCY default (its slot): as the ACK default note's Next 4.
