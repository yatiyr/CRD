# 2026-12-14: the TSan permute SEGV's diagnostics, and the TURN host's coalesced receives

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Rows: [SIMD-PERF](../ROADMAP.md#slice-simd-perf) (the TSan fault), [NET-REACH](../ROADMAP.md#slice-net-reach).

## CI

- 49181019986 (9a2b7e52f): its newly finished reds (android, linux-gcc-relwithdebinfo, the four arm64 lanes) fail only
  `crd-repository-tools`, `crd-check-registers` and `crd-comply-sanctions-import`: the register's Sudan entry
  (resolution 2830 ended on 2026-12-11). 49200743697 (8c41ef47f) is still queued; 49192866498 was cancelled.

## The TSan SEGV in `crd-hesap-tensor-permute-kernels-at-sse2` "permute board arms"

- **The hosted fault (job 151200083632, 2f0b20e15):** after 104 s, a WRITE to 0x563b8636a695 in the executable's own
  image (0.88 MiB above the pc), bp 0x1000000000000000; TSan's report faulted again and aborted as a "nested bug in
  the same thread" before printing any frame.
- **Reproduction, bounded:** on WSL's linux-clang-tsan tree (HEAD e686c5f5a), `CRD_CPU_LEVEL=sse2`, the preset's
  `TSAN_OPTIONS`, `setarch -R`: 200 runs, 8 copies at once (each case runs at 16 workers), 25 rounds, under `nice` and
  part of the time beside an ASan build: 0 failures. linux-gcc-asan (ASan and UBSan, halt on error): 20 runs, 4 at a
  time, 0 failures. No jobs or tensor source changed between the passing run (49115212829) and the failing one.
- **The cause is unproven.** My reading, not tested: the faulting code used rbp as a general register (the sanitizer
  runtime, or an interceptor such as memcpy, whose odd address suits a byte store), not as an instrumented frame's.
- **Diagnostics now in place:** the TSan test preset (and `tsan-host-check.py`, held equal by its test) adds
  `fast_unwind_on_fatal=1 dump_instruction_bytes=1`. A toy that smashes rbp to 0x1000000000000000 and writes into
  read-only data reproduces the hosted output exactly under the old options (nested bug, no frame); with the new ones
  it prints `#0 wild(char volatile*) segv.cpp:6:10`, the code bytes at the pc and a summary. The next hosted fault
  names its function and line.

## NET-REACH: the TURN host reads and sends trains (S87 decision 5)

- **Coalesced receives:** every listener and relayed socket asks for UDP GRO (URO on Windows) by default
  (`TurnHostConfig::coalesce_receive`, `train_slots`); trains are split in place by `detail::split_train`, now the one
  helper IoLoop uses too. A turn counts datagrams (`batch` x `batches_per_poll`), so a sender that does not segment
  keeps its share. The send stage holds two longest trains end to end (128 datagrams, 144 KiB, against 2 MiB of
  `batch` slots), so a train read whole leaves in one segmented send.
- **Board:** `crd-quic-board --role turn --coalesce 0|1` and a `trains` count; `quic_board.py --turn` adds the control
  arm `relayed without trains`, which must join no train.
- **Tests:** `[turn-host]` 10 cases. Trains both ways, cut past `slot_bytes` in three shapes; 16, 16, 8 datagrams per turn
  of an unsegmented sender, coalescing or not (HEAD's count); a 64-datagram train relayed is read by a coalescing
  peer in one receive. Mutants, each failing its case: no train reads; no train count; no `slot_bytes` cut; a
  budget counting receives (8, 8, 8); a 32-datagram stage (two reads). Release and debug, `[turn-host],[relayed-quic],
  [turn],[io-loop]` 87 cases 3 and 1 times; win-debug `[turn-host],[relayed-quic]` twice in each ready-set arm.
  `[.netns]` under `unshare -Urn` (debug): 20 cases pass. `crd-net-quic-board-guarded-check`'s command on the
  public-checks tree, now four TURN arms: 6 s and 3 s against its 300 s timeout.

## Evidence (linux-gcc-release, best of 5 interleaved rounds, MiB per CPU-second at both ends, two runs)

HEAD (6690fad31) beside this tree in each run for the plain rows; the TURN arms of HEAD's tree with its own driver,
in runs alternating with this tree's.

| row | 1 MiB windows, HEAD | this tree | fixed 64 KiB, HEAD | this tree |
|---|---|---|---|---|
| crd-net (baseline arm) | 863, 869 | 874, 869 | 518, 524 | 524, 527 |
| guarded (baseline arm) | 853, 856 | 869, 869 | 522, 524 | 520, 530 |
| relayed | 682, 676 | 806, 819 | 376, 382 | 418, 419 |
| relayed, no trains (control) | | 701, 715 | | 383, 385 |
| relayed without DF | 595, 600 | 725, 743 | 352, 354 | 389, 393 |
| relay alone (relayed) | 1,648, 1,636 | 3,352, 3,372 | 773, 762 | 1,002, 977 |
| relayed client system us per MiB | 329, 333 | 189, 138 | 731, 607 | 540, 529 |

- **Cause proven by the control, not a kernel profile:** `perf_event_paranoid` is 2 here, so no kernel samples. The
  control arm differs only in the server's GRO and doubles the client's system time again (290, 284 us per MiB).
- **Nothing regressed:** the plain and guarded rows are within 2% of HEAD in both runs, IoLoop's split now shared.
- **Left:** the server's end reads 32.7 and 31.6 datagrams per receive on the relayed arm against 39.7 direct.
