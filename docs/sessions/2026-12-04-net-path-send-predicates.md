# 2026-12-04: NET-PATH, the bulk send path's pacing division and slot predicates cut, measured by instruction counts

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the flight hold](2026-12-04-net-path-flight-hold.md) (the bulk
gap). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
here (linux-gcc-release, -relwithdebinfo, -debug, linux-clang-fuzz); no cloud machine. **CI:** nothing to fix:
47342913403 (5ce9fdf1) has no failed job with 10 still running; 47374765298 (2160c630) is pending.

## Gate and figures (callgrind; WSL2 exposes no hardware counters, the board cannot resolve 2 points)

The board's bulk client (32 MiB, 1 MiB windows, 16 streams), user code outside jitterentropy's start-up: HEAD 344.61M
and 344.66M Ir, this change 331.52M and 331.76M, **-3.8%** (about 555 Ir a datagram of 23,630; pairs within 0.02% and
0.07%). Self Ir: `__udivti3` 0.69M to 0, `pace` 4.45M to 4.02M, `backup_held` 3.72M to 0.12M, `can_acknowledge` 2.02M
to 0.09M, `ack_rider` 0.63M to 0.02M, `refreshable` 4.37M to 2.16M.

## The cuts (all exact)

- `multiply_divide` divides natively when the product fits 64 bits (a multiply for a constant divisor; clang-cl and
  ARM64 MSVC skip the 64-step restoring loop). `turn_reach` gives `congestion_turn_coarse` and `turn_most` one
  division (`m_quantum_max` is set with `m_datagram` in both window controllers' `size_windows`).
- `choose_ack_slot` ranks the other slots first and asks the carrier only when one carries (a carrier ranking before
  the best is within its eighth anyway); `write_frames` asks `ack_rider()` only where it decides. Asked later in the
  loop than before, it reads the same: `write_ack` and `record` write nothing `carries_acks` reads.
- `m_peer_backups` (in padding after `m_paths_blocked_owed`) says whether any peer PATH_STATUS is Backup, recounted at
  its two writes, so `backup_held` scans nothing without one.

## Proof

- The window controllers' grid (400 NewReno and CUBIC rows) is identical to HEAD's; the executor-served case passes;
  `[wide-multiply]` holds 20,000 random operands to the restoring division, at least 1,000 each side of 64 bits.
- Differential oracles (not committed) aborted on any difference between the old and new carrier, ACK-ride and backup
  answers: the full debug suite passed with them (1,281 of 1,289, 8 skip), the connection corpus replayed and its
  libFuzzer ran 300 s (12,487 runs), clean; the congestion corpus and libFuzzer (527,003 runs) ran without one.
- Teeth: without the recount at PATH_STATUS the backup-path case fails 12 checks; asking no carrier fails the path
  ID 1 case.
- Board, five interleaved rounds of relwithdebinfo binaries against HEAD's: 1 MiB windows client 1,229 against 1,196
  MiB per CPU-second (both ends 688 against 671); fixed 64 KiB 793 against 784.
- Committed source: debug `[quic-connection],[congestion]` and `[wide-multiply]` pass, the 19 guards pass, LLVM 22
  tidy is clean on the three changed sources.

## Next

1. CI: 47342913403 (win-debug `diag10c`), the first finished run holding 6706bc9c to this batch, and the stream
   fuzzer's MSVC build there.
2. The bulk gap by callgrind: `pace` still divides by the RTT twice a datagram (4.0M Ir), `path_open` and the 13
   `data_path` calls a datagram, `has_frame` from `has_data` (7.4M), `probe_period_ns` and `pto_time` each packet
   (5.2M), the copy into the send buffer, then the server's wakes (16 a MiB against msquic's 3.4).
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
