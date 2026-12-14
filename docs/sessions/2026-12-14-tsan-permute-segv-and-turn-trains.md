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
