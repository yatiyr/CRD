# 2026-12-04: NET-PATH, the turn case's cost cut by checking each read as one assertion

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the address compares](2026-12-04-net-path-address-compare.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and
win-debug here; no cloud machine.

**CI:** the rerun of job 145088139929 (attempt 2 of 47342913403) was cancelled by a newer push before any job ran; the
DX12 curve entry in `tests/support/diag/nonreproduced-failures.json` says so. 47398217053 (96bac4c6) is still running
with no failed job; 47406587800 (ab69659b) is pending.

## Cause

The case "a connection an executor serves once a turn ..." made 1,126,143,950 Catch2 assertions: `drain` in
`quic_stream_fixture.hpp` ran one `REQUIRE` per received byte, and the case moves 31 transfers of 32 MiB and five
16 MiB writes (about 1.124e9 bytes). The simulated transfers themselves cost the rest.

## Change (test only; no claim dropped)

`require_pattern` compares every byte of a read in a plain loop and fails at the first wrong one with its stream
offset, pattern and both values; one assertion a read. `drain` and the three other per-byte loops
(`test_quic_connection.cpp` twice, `test_quic_stream_set.cpp` once) use it. The fuzzers' loops are unchanged.

## Proof

- linux-gcc-debug: 1,126,143,950 assertions and 68.4 s wall to 2,142,427 and 11.1 to 12.1 s (two runs).
- win-debug: 324 s (HEAD's binary, built from 04e68fb4's engine) to 21.7 s.
- Tooth: expecting byte 3,000,000 one higher fails the case at "byte 3000000 of pattern 0" (6,896 assertions in).
- Whole crd-net-tests debug suite: 1,282 of 1,290 pass (8 skip), 40,541,784 assertions, 119.7 s wall.
- Guards: 18 of 19 pass on the Linux tree; `crd-check-diag-runbooks` fails there because that partially built tree
  lacks the diagnostic suites' tests (38 "no test of this tree matches"), and passes on the fully built win-debug tree.
- LLVM 22 tidy clean on the three touched sources; clang-format 22 leaves the added lines unchanged.

## Next

1. CI: the first finished run holding 6706bc9c through this batch (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC
   build); win-debug-scalar's DX12 curve case in the next run whose tier holds that lane.
2. The bulk gap: the owed-frame mask for `write_frames` (the 24M ceiling); `pending`'s walk in `write_streams`,
   `pace` twice a datagram and the 13 `data_path` calls; the copy into the send buffer; then the server's wakes (16 a
   MiB against msquic's 3.4) and the client's system time.
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
