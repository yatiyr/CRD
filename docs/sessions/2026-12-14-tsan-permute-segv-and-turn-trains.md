# 2026-12-14: the TSan permute SEGV's diagnostics, and the TURN host's coalesced receives

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Rows: [SIMD-PERF](../ROADMAP.md#slice-simd-perf) (the TSan fault), [NET-REACH](../ROADMAP.md#slice-net-reach).

## CI

- 49181019986 (9a2b7e52f): every finished red (android, relwithdebinfo, the arm64 lanes, win-asan 1, linux-gcc-asan 2,
  win-clang-cl-shipping) fails only the register's Sudan entry tests; linux-clang-tsan was still running.

## The TSan SEGV in `crd-hesap-tensor-permute-kernels-at-sse2` "permute board arms"

- **Hosted fault (job 151200083632, 2f0b20e15):** after 104 s, a WRITE into the executable's image, bp
  0x1000000000000000; the report faulted again ("nested bug") before any frame.
- **Bounded reproduction, none:** linux-clang-tsan, `CRD_CPU_LEVEL=sse2`, the preset's options: 200 runs, 8 copies at
  once of 16 workers, partly beside a build (23 s a run here, not the hosted 104 s on 4 CPUs); gcc ASan and UBSan: 20
  runs. No jobs or tensor source changed between the passing and failing hosted runs. **The cause is unproven.**
- **Diagnostics:** the TSan preset (and `tsan-host-check.py`) add `fast_unwind_on_fatal=1 dump_instruction_bytes=1`.
  On a toy that smashes rbp and writes into read-only data, the old options print the hosted output exactly; the new
  ones print `#0 wild(char volatile*) segv.cpp:6:10` and the code bytes. Shown on the toy only.

## NET-REACH: the TURN host reads and sends trains (S87 decision 5)

- Every socket asks for UDP GRO or URO (`coalesce_receive`, `train_slots`); `detail::split_train` splits trains for
  both IoLoop and the host; a turn counts datagrams; the stage holds two whole trains (128 datagrams, 144 KiB).
- Board: `--role turn --coalesce 0|1`, a `trains` count, and the control arm `relayed without trains`.
- Tests: `[turn-host]` 10 cases (trains both ways and cut three ways; 16, 16, 8 datagrams a turn of an unsegmented
  sender, HEAD's count; a 64-datagram train relayed in one read). Five mutants on the final code each fail a case: no
  train reads, no train count, no `slot_bytes` cut, a receive-counted budget (8, 8, 8), a 32-datagram stage. Linux
  release and debug, win-debug in all three ready-set arms, `[.netns]` (20 cases), the guarded board check on
  public-checks in 6 s, and the debug lane's 19 guard CTests (only the register's red).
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

## Next

1. CI: audit 49200743697 (8c41ef47f), the rest of 49181019986 (its linux-clang-tsan permute case), and the first run
   covering 2eb2a1149 (URO on Windows, macOS, ARM64, sanitizers, win-tidy on `split_train`).
2. A macOS red in the move case: read its first-refusal message.
3. The server-relays board arm, then the relayed server end's 32.7 datagrams per receive.
