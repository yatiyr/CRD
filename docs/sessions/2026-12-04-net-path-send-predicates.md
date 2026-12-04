# 2026-12-04: NET-PATH, the bulk send path's pacing division and slot predicates cut, measured by instruction counts

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the flight hold](2026-12-04-net-path-flight-hold.md) (the bulk
gap). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2
here (linux-gcc-release, -relwithdebinfo, -debug, linux-clang-fuzz); no cloud machine. **CI:** nothing to fix:
47342913403 (5ce9fdf1) has no failed job with 10 still running; 47374765298 (2160c630) is pending.

## The gate: callgrind instruction counts

WSL2 exposes no hardware counters (`perf stat` reads `<not supported>`), and the board cannot resolve a 2-point cut
(batch 11's 2.5 points read flat). The client of the board's bulk run (32 MiB, 1 MiB windows, 16 streams) under
callgrind, its user code outside jitterentropy's start-up: HEAD 344,605,077 and 344,656,492 Ir in two runs, this
change 331,521,669 and 331,756,566, **-3.8%** (about 555 Ir a datagram of 23,630), each pair within 0.02%.

## The cuts (all exact)

- `multiply_divide` divides natively when the product fits 64 bits (a multiply for a constant divisor): `__udivti3`
  goes from 690,150 Ir to none; on clang-cl and ARM64 MSVC it skips the 64-step restoring loop.
- A host turn's bytes are read once: `turn_reach` serves `congestion_turn_coarse` and `turn_most`, which read them
  twice (`WindowController::pace` 4.45M to 4.02M Ir).
- `choose_ack_slot` ranks the other slots first and asks the carrier only when one of them carries (a carrier that
  ranks before the best is within its eighth anyway); `write_frames` asks `ack_rider()` only where it decides.
  `ack_rider` 0.63M to 0.02M, `can_acknowledge` 2.02M to 0.09M, `refreshable` 4.37M to 2.16M self.
- `m_peer_backups` records whether any peer PATH_STATUS is Backup, recounted at its two writes, so `backup_held` scans
  nothing on a connection with none (3.72M to 0.12M).

## Proof

- The window controllers' grid (400 NewReno and CUBIC rows) is identical to HEAD's; the executor-served connection
  case passes. `[wide-multiply]` checks 20,000 random operands against the restoring division, now with at least
  1,000 on each side of the 64-bit product.
- Differential oracles (not committed) compared the old and new carrier, ACK-ride and backup answers at every call, with
  an abort on any difference: the full debug suite passed (1,281 of 1,289 cases, 8 skip), the connection and congestion
  corpora replayed, and libFuzzer ran 300 s each with them in (12,487 and 527,003 runs), clean.
- Teeth: without the recount at PATH_STATUS the backup-path case fails (12 checks); asking no carrier fails the path
  ID 1 case.
- Board, five interleaved rounds against HEAD's relwithdebinfo binary: 1 MiB windows client 1,229 against 1,196 MiB per
  CPU-second (both ends 688 against 671); fixed 64 KiB 793 against 784 (437 against 433).
- The committed source (oracles out): debug `[quic-connection],[congestion]` 251 cases and `[wide-multiply]` pass,
  the 19 guards pass, LLVM 22 tidy is clean on the three changed sources.

## Next

1. CI: 47342913403 (its win-debug `diag10c`), then the first finished run holding 6706bc9c to this batch, and the
   stream fuzzer's MSVC build there.
2. The bulk gap by callgrind: `has_frame` from `has_data` (7.4M Ir, 312 a datagram), `probe_period_ns` and `pto_time`
   re-armed every packet (5.2M), the copy into the send buffer, then the server's wakes (16 a MiB against msquic's 3.4).
3. The slow-start hold's two preconditions (a coarse turn bursts its whole datagrams under a train; whether the train
   cap or the window answers a coarse host's loss), then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
