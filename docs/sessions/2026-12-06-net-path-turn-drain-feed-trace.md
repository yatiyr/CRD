# 2026-12-06: NET-PATH, why the jittered 1 ms row loses version 13's lesson under the turn gate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[same-binary note](2026-12-05-net-path-v13-same-binary.md)'s Next 2). User decision on record (2026-11-01): "I WANT NET
DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine; no engine change.
**CI:** nothing to fix: 47548015040 passed; 47570884197 (the first run holding 30f4f2a0 and fa462250) is running.

**Split gate (one binary, the half-quantum arm plus a trace).** The executor's jittered 1 ms rows, CUBIC and NewReno
alike: version 12 53 drops, 0 reductions, 118.8 MB/s; the gated arm 16, 1, 118.8; read site ungated 16, 1, 118.8;
feed site ungated 0, 0, **104.6**. The feed decides, and its 0 drops cost 12% of the rate. The exact 1 ms rows
read 128 drops and no reduction under every arm. There the lesson fires 3 times from 1,180 ms, after the drops, and
teaches the link's 125,120 bytes: 120.5 against version 12's 119.7 MB/s.

**Three causes, traced.**
1. The gate keeps the feed shut from the first data ACK (1,007 ms) to 1,027 ms. Until 1,021 ms no turn is measured
   (0). From 1,021 to 1,027 ms it reads 9,600 ns, with paced at 969 us, because the first ACK-gap window holds a
   9.6 us gap. By arithmetic and elimination, not a traced datagram, that gap is two of `pair.confirm()`'s
   event-driven instants one 1,200-byte datagram apart at 1 Gbit/s: the fixture's unserved handshake, not a coarse
   host's. Whether those 6 ms alone cost the lesson is not isolated.
2. Heads stand without a queue. Train heads read 2.03, 3.0 and 4.0 ms against a 2.03 ms base: the server's turn wait
   for its ACK plus the client's wait to read it. Half a turn over the base flags them standing. The ungated feed
   counts from 1,007 ms. Its first reading (14,352) came while the turn read 0, then 9,600 ns, when every head passes
   the base plus half a turn. Then 52,072 and 84,640 bytes a turn, and it teaches 83,904 at 1,069 ms. The link drains
   125,000 a turn, so it is right for the wrong reason.
3. A drain per ACK instant passes the turn's. A third of the client's turns read no ACK frame: mean instant gap 1.34
   to 1.37 ms against a 1 ms turn, 91 of 270 gaps over 1.5 turns. The gated feed opens at 1,027 ms and reads 139,656
   to 196,757 bytes. The lesson fires at 1,085 ms (cap 195,776), after the 16 drops. The ratio does not close:
   196,757 over 1.37 is still about 143,600 against 125,000, a residual not yet explained.

**Arm tried and rejected:** a window of 8 ACK instants that stands only when its least head stands, with the drain
taken as that window's mean. It fails the version 13 unit case on the simulator's exact 1 ms row. It is inert
for NewReno: 8 against 9 reductions (the check reads 32 <= 9 at four times), drops 605 against 605, and 234 against
234 on the 20 ms path. CUBIC is worse: 10 against 10 reductions, drops 656 against 617. NewReno's taught cap is
128,400. The executor's jittered row reads 27 drops and 1 reduction. Saved, with the trace, in
`~/cerid-track-c-build/arms/` as `2026-12-06-v13-least-head-window-and-trace-on-f0499d9e.diff` (the scripts as
`2026-12-06-c7-trace-and-split-gate.py` and `-c8-least-head-window.py`). Version 13 stays held.

## Next

1. CI: 47570884197 (running, the first run holding 30f4f2a0 and fa462250: MSVC, ARM64, clang, ASan, TSan, tidy),
   then 47572037500. The asking case's bound has no margin.
2. This chain, its next rotation slot. First, a served jittered 1 ms row at 1 Gbit/s (handshake turned) to isolate
   cause 1. Second, why the least-head window is inert on the exact row. Third, cause 3's residual. Then one arm:
   the drain as the window's bytes over its gaps times the host's turn (tried alone on 2026-12-05, when it failed
   the executor case), and standing judged above the two-turn wait. Decide whether handshake ACK instants may enter
   the turn. Then the unit case, the executor, the
   1 MiB loopback same-binary pair twice, fuzz and tidy. After that, version 12's mislabel, the fixture's in-phase
   tie, RFC 9002 7.8 with 2196 `Flow`, 750 us over 20 ms (0 reductions on 876 drops), the jittered 1 ms estimator
   (this trace's causes 2 and 3 are its first evidence), the 500 us jittered row, the short cap that halves 60 Hz,
   and 750 us 119.33.
3. Bulk gap, two batches, causes first, as in the [bound note](2026-12-06-net-path-ask-row-bound-restored.md)'s
   Next 3 and 4, every item carried.
4. Rotation, other item (alternating; ACK_FREQUENCY had 2026-12-05's): the loss response on a single-datagram-loss
   link, which has had no batch since 2026-12-03. Then ACK_FREQUENCY's items as the ACK default note's Next 4, BBR
   (one in three), the Windows and macOS waits, and the coarse share.
