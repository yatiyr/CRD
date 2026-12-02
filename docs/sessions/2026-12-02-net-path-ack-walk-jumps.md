# 2026-12-02: NET-PATH, the ACK walks jump acknowledged stretches

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [S37](../design/network-foundation.md#quic-recovery).
Follows [the return-path note](2026-12-02-net-path-bbr-ack-path.md). All runs on this PC (WSL2 linux-gcc-debug,
-release and linux-clang-fuzz). **CI first:** nothing to fix; 46754853982 (472bae66) has its Windows lanes green
(the under-1 ms wait checks hold there) and only win-tidy failed, which 415facd0 fixes.

## Landed (989cf175)

Settled entries leave only from the head, so a lost packet held a probe period keeps every later acknowledged entry
stored, and each ACK frame walked them three times (mark, loss detection from index 0, events) plus once in the
unsent check. Now an acknowledged entry holds a jump to the next entry that may not be (path halving), in the loss
time's storage (`QuicSentEntry` keeps its size); a jump in the loss walk closes a persistent-congestion run. Each
entry counts the skips up to it (`gaps`, in the padding), so a range's unsent check is two binary searches and its
boundary entry, the old semantics exactly. `QuicRecovery::visited()` counts the entries looked at.

## Evidence

- Gate (new case, 8,192 stored behind a held loss, 4,094 frames each naming the whole stretch): 57,313 visits,
  14 a frame. Teeth: the walks without jumps (HEAD's) take 50,348,009, 12,298 a frame, and fail it.
- New cases: an acknowledgement from an earlier frame still splits a lost run (teeth: no close on a jump fails it);
  a range joining two acknowledged stretches across a skipped number is refused (teeth: no gap count fails it and
  four older cases).
- crd-net-tests 1,224 cases (8 skipped) and the 189 net CTests (every net fuzz corpus) pass on linux-gcc-debug.
  libFuzzer `crd-fuzz-net-quic-recovery` 480 s, seed 1, scratch directory: 513,953 runs, clean.
- 1 Gbit/s, 150 ms, 0.01% loss, 128 MiB, 16 MiB windows, interleaved fixed-size runs (a scratch driver over
  `quic_board.run`), MiB per CPU-second, both ends: this tree at the default storage 37.6 to 161.8, median 120 (20
  runs); HEAD 33.8 to 150.6, median 99 (20); at 1,024 packets 108 (this tree) and 106 (HEAD), 8 each. The loss
  timing makes runs bimodal (2 to 4 MiB/s after an early loss, at both builds), so the ranges overlap.
- The 30% `ack_frame` share was not reproduced: perf on the client reads 13 to 17% (this tree) and 9 to 15% (HEAD)
  self time; it is the per-packet settlement inlined there, which the bulk-path cost item covers. The board's slope
  tables are unusable under random loss (negative slopes), hence the fixed-size runs.

## Next

1. NET-PATH's next Remaining item with a local deterministic gate. BBR returns as a fixture whose return delay falls
   35 ms in a round, failing on HEAD, before any BBR change.
