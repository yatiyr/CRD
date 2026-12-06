# 2026-12-06: NET-PATH, the congestion fuzzer reaches the turn drain's lesson

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain slot (the
[version 13 note](2026-12-06-net-path-v13-data-ack-turn.md)'s Next 3: whether `fuzz_congestion` reaches the lesson).
User decisions (2026-11-01): "approve the downloads we need to do everything properly, I will contect a lawyer later!"
and "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-clang-fuzz plus a scratch
source-coverage tree of it (`-fprofile-instr-generate -fcoverage-mapping`); no cloud machine. **CI:** nothing red
(47651431097 queued, 47659741715 pending; 47657944584 cancelled).

**Finding: it did not.** Replayed under source coverage, the 19 committed inputs and seven long campaigns' corpora
(`fuzz-n28-4242`, `-777`, `-n26`, `-v13g`, `-t2`, `-d4`, `-v12f`: 12,956 inputs) never enter `grow_train`'s lesson
block (`congestion.cpp` 908 to 919: 0 hits). `turn_drain()` read a drain 412 times, but no trains outran it: a
cap past one train needs a measured turn of half a quantum or more, a rate whose turn passes a train, and rounds
whose trains reach each growth, and random inputs never held all three.

**Landed (838f7833d):** two seeds (`cubic-turn-drain-train`, `cubic-turn-drain-wide`): CUBIC, paced, a 1 ms host
turn, 20 rounds whose trains reach the cap as it doubles, then a queue standing three turns deep. On 1,200-byte
datagrams the lesson cuts the cap to one train through version 16's past-waits stand; on 17,456-byte datagrams to
the drain, five datagrams a turn (version 13's reading). Coverage of the two seeds: lesson 2 hits, drain reading 3,
past-waits reading 3. A new oracle: CUBIC's and NewReno's train cap falls at an ACK frame only by that lesson (version
13 or later, a host turning every half a send quantum or more), to whole datagrams of one train or more.
**Teeth:** a lesson cutting to half the drain fails both seeds; a drain not floored to whole datagrams fails the wide
seed only (the narrow one teaches one train). Restored and rebuilt afterwards.
**Gates:** the nine existing seeds regenerate byte-identical; all 12,977 replayed inputs pass the new oracle;
libFuzzer from the corpus, seeds 4242 and 777, 240 s each: 291,047 and 299,515 runs, no failure; their corpora
(1,808 and 1,881 inputs) replayed under coverage enter the lesson 38 times (0 before), the drain reading 206 and the
past-waits reading 263. Allman, repository, generated and master-plan checks pass.

## Next

1. CI: 47651431097 (version 16's first hosted run) and 47659741715. Fix every red first.
2. The regression (first priority): DS plus a sender-limited reading that ends slow start without cutting the cap
   (the jittered 1 ms rows' early exit), gated on drained_turn(); then the 60 Hz jittered row, the grid and the
   stamped 1 ms row ([latch note](2026-12-06-net-path-irregular-latch-review.md)'s Next 3).
3. Rotation (next: another item): ACK_FREQUENCY on by default; macOS kqueue ready set and hang-up wake.
4. Startup chain, carried: the jittered 1 ms estimator, version 12's mislabel, the in-phase tie, RFC 9002 7.8 with
   2196 `Flow`, 750 us over 20 ms, the short cap that halves 60 Hz, 750 us 119.33.
5. Carried: the cap band's credit resonance (the 114,000 to 116,000 flip); a standing-queue proof; the growth rule;
   the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave; random-loss
   1% and 0.01% rounds; BBR (one in three).
