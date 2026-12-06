# 2026-12-06: NET-PATH, version 13 lands: the turn drain's lesson, the turn from the data's ACK frames

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[feed-trace note](2026-12-06-net-path-turn-drain-feed-trace.md)'s Next 2). User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release, debug, clang-fuzz and
public-checks; no cloud machine. **CI:** nothing to fix (47583801356 has no failed job, 6 running; 47593943516
was cancelled).

**Cause 1 isolated (prediction first: if the unserved handshake alone costs the lesson, a served row and a row whose
turn ignores handshake ACK frames both read 0 drops).** A trace of each ACK frame's space: the 9.6 us gap is two
Initial ACK frames (1,002,009,600 and 1,002,019,200 ns), one 1,200-byte datagram apart. The jittered 1 ms 1 MiB rows
(half-quantum arm, CUBIC and NewReno alike): unserved 16 drops, 1 reduction, 118.8 MB/s; served 0, 0, 117.0; the turn
from Application frames only 0, 0, 117.3 (gate open at 1,021 against 1,027 ms, lesson at 1,069 ms, cap 107,456; served
1,070 ms, 105,984). Version 12: 53 and 51 drops, no reduction, 118.8 and 118.9.

**Landed:** interface version 13, the turn drain (`TurnDrain`, the 2026-12-05 lesson) on hosts turning every half a
send quantum or more, and the host's turn from the ACK frames that acknowledge Application data (a frame flag set in
`on_acked`; version 12 and earlier unchanged). Executor rows (version 12 / 13, one binary, every version 12 row equal
to the credit-cut note's HEAD values): 750 us first slow start 338 / 130 drops (2 / 0 reductions), 500 us 163 / 175 and
jittered 164 / 177, 50 us 194 / 194, exact 1 ms 128 / 128 at 119.7 / 120.5 MB/s. The 500 us rise is version 12
reading the handshake's 9.6 us as their turn for 3 ms (trace: 9,600 from 1,006.7 to 1,009.7 ms); version 12 with the
frame rule alone reads 175 and 177 too (750 us: 165). New check: the 500 us, jittered 500 us and 750 us hosts' first
slow start at or under the 50 us host's (version 12's 338 fails it). Without the frame rule the executor case fails
(1 reduction against the exact host's 0).

**Gates:** release `~[.]` 1,305 passed; debug `[congestion]` 46 cases and the executor case; 19 CTest guards;
`fuzz_congestion` 300 s (520,053 runs), replay clean; LLVM 22 tidy clean; ngtcp2, picoquic and msquic interop and
`crd-net-quic-board-check` passed (public-checks). Same-binary boards, MiB per CPU-second best/median, 13 against 12
(rule fixed first: hold if 13's median falls over 2% beyond a 12/12 control's spread in two runs): 1 MiB, 10 rounds,
842/822 against 833/815 and, swapped, 853/829 against 859/833, a 12/12 control 835/816 against 852/809; 5 rounds 64 KiB
777/750 against 770/760 and 778/763 against 784/750, netem 4 MiB 108/106 against 108/106 and 107/104 against 108/107.
No hold. The lesson cannot fire on either board: sender turns read 4 to 170 us (the gate is 500 us), caps equal.
**Fixed on the way:** `fuzz_congestion`'s seed writer overflowed its coupled buffer by 18 bytes (ASan, `--seed`);
sized to its 269 operations, the regenerated seeds equal the corpus.

## Next

1. CI: the first run holding this commit, MSVC first (the controller grew by `TurnDrain` and two `u64`; the
   path-control slot check), then ARM64, ASan, TSan, tidy.
2. Bulk gap (its turn), every item of the [credit-queue note](2026-12-06-net-path-lossless-credit-queue.md)'s Next 2.
3. This chain, carried: served 500 us reads 207 first-slow-start drops under both versions, over the 50 us host's 194;
   the jittered 1 ms estimator (its cap teaches 107 KB against the link's 125 KB a turn, 117.3 against 118.8 MB/s;
   causes 2 and 3, cause 3's residual); the 500 us jittered row; version 12's mislabel; the fixture's in-phase tie;
   RFC 9002 7.8 with 2196 `Flow`; 750 us over 20 ms; the short cap that halves 60 Hz; 750 us 119.33; whether
   `fuzz_congestion` reaches the lesson (a coarse-turn seed if not).
4. NET-DEBUG: per-cause blocked time, as msquic's stream statistics report it, read from its source first.
5. Rotation, other item: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
