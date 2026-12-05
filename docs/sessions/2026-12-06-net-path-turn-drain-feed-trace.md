# 2026-12-06: NET-PATH, why the jittered 1 ms row loses version 13's lesson under the turn gate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[same-binary note](2026-12-05-net-path-v13-same-binary.md)'s Next 2). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47548015040 passed; 47570884197 (the first run holding 30f4f2a0 and fa462250) is queued.

**Split gate (one binary, the half-quantum arm plus a trace).** The executor's jittered 1 ms rows, CUBIC and NewReno
alike: version 12 53 drops, 0 reductions, 118.8 MB/s; the gated arm 16, 1, 118.8; read site ungated 16, 1, 118.8;
feed site ungated 0, 0, **104.6**. The feed decides, and its 0 drops cost 12% of the rate. The exact 1 ms rows
read 128 drops and no reduction under every arm (the lesson never fires there).

**Three causes, traced.**
1. The turn reads 9,600 ns from 1,018 to 1,027 ms (paced 969 us): the first ACK-gap window holds the instants of
   `pair.confirm()`, which runs event-driven, 9.6 us apart (one 1,200-byte datagram at 1 Gbit/s). The gate keeps the
   feed shut for those turns. This is the fixture's unserved handshake, not a coarse host's.
2. Heads stand without a queue. Train heads read 2.03, 3.0 and 4.0 ms against a 2.03 ms base: the server's turn wait
   for its ACK plus the client's wait to read it. Half a turn over the base flags them standing. The ungated feed
   counts those turns from 1,021 ms, reads 14,352, then 52,072, then 84,640 bytes a turn, and teaches 83,904 at
   1,069 ms. The link drains 125,000 a turn, so it is right for the wrong reason.
3. A drain per ACK instant passes the turn's. A third of the client's turns read no ACK frame: mean instant gap 1.34
   to 1.37 ms against a 1 ms turn, 91 of 270 gaps over 1.5 turns. The gated feed opens at 1,027 ms and reads 139,656
   to 196,757 bytes. The lesson fires at 1,085 ms (cap 195,776), after the 16 drops.

**Arm tried and rejected:** a window of 8 ACK instants that stands only when its least head stands, with the drain
taken as that window's mean. On the simulator's exact 1 ms row it fails the version 13 unit case: 32 against 9
reductions; drops 605 against 605 (NewReno), 656 against 617 (CUBIC); cap 128,400. The executor's jittered row
reads 27 drops and 1 reduction. Saved, with the trace, in `~/cerid-track-c-build/arms/` as
`2026-12-06-v13-least-head-window-and-trace-on-f0499d9e.diff` (the scripts as `2026-12-06-c7-trace-and-split-gate.py`
and `-c8-least-head-window.py`). Version 13 stays held.

## Next

1. CI: 47570884197 (MSVC, ARM64, clang, ASan, TSan, tidy). The asking case's bound has no margin.
2. This chain, its next rotation slot. Build one arm from these causes: the drain as the window's bytes over its gaps
   times the host's turn (tried alone on 2026-12-05, when it failed the executor case), and standing judged above the
   two-turn wait. Decide whether handshake ACK instants may enter the turn. Then the unit case, the executor, the
   1 MiB loopback same-binary pair twice, fuzz and tidy. After that, version 12's mislabel, the fixture's in-phase
   tie, RFC 9002 7.8 with 2196 `Flow`, 750 us over 20 ms (0 reductions on 876 drops), the 500 us jittered row, the
   short cap that halves 60 Hz, and 750 us 119.33.
3. Bulk gap, two batches, causes first, as in the [bound note](2026-12-06-net-path-ask-row-bound-restored.md)'s
   Next 3 and 4, every item carried.
4. ACK_FREQUENCY default, its slot: as in the ACK default note's Next 4.
