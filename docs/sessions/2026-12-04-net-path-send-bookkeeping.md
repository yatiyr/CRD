# 2026-12-04: NET-PATH, the send path's timer arm and frame predicates cut, measured by instruction counts

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the send predicates](2026-12-04-net-path-send-predicates.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and
win-debug here; no cloud machine.

**CI:** 47342913403's win-debug passed `diag10c`'s DX12 removal case (register entry updated). Its win-debug-scalar job
failed `D-007 B18-f DX12 ... TraceRayCurves` (WARP missed 21 of the oracle's 45 hits) with no GPU change in range; only
that lane runs the pinned WARP 1.0.20, passing on image 20261123 and failing on 20261129. Registered as
`win-debug-scalar-dx12-curve-traversal-device-misses`.

## The cuts (all exact)

- `pto_time` computes a probe period only for a space with ack-eliciting packets in flight (six a packet before, for
  the one that counts); the anti-deadlock arm moves into `arm`, which asks `any_eliciting_in_flight` once.
- `has_frame` walks the listed streams first, data before control frames, then the connection's frames; `has_data`
  asks its flags, then `has_frame`, then the scans, the abandon scan lazy. Every term only reads state
  (`QuicSendBuffer::next` only raises a bound below which no byte is lost).
- `mul_sat` divides by its constant operand, so the persistent congestion period (asked once a datagram) tests
  overflow with a compare on every compiler; GCC already rewrote the old form so (no `div` in either binary's
  `persistent_congestion_ns`), compilers without that rewrite divided. `static_assert`s hold its exact and saturated
  edges.

## Proof

- Callgrind, the board's 32 MiB bulk run, Ir outside jitterentropy's one-off start-up (program total less
  `tree_jitter_initialize_once`; it reads last batch's build at 330.3M, where that note's metric read 331.5M): client
  HEAD 329.98M and 330.21M, this change 322.72M and 322.82M, **-2.2%**; server 235.28M to 224.64M, **-4.5%**.
- Differential oracles (not committed) trapped on any difference in the old and new `has_frame`, `has_data` and
  `pto_time` answers: the full debug suite passed (1,281 of 1,289, 8 skip), the connection, recovery and stream-set
  corpora and 300 s libFuzzer each ran clean (13,841, 400,927 and 799,586 runs). Without them the corpora replay
  clean, 300 s more ran clean on connection (14,180 runs) and stream set (866,771), and the build reads 322.73M.
- Board, five interleaved rounds against HEAD's relwithdebinfo binary: 1 MiB windows client 1,269 against 1,234 MiB
  per CPU-second (both ends 717 against 698); fixed 64 KiB 812 against 795.
- Debug net suites pass (468 of 476, 8 skip), the 19 guards pass, LLVM 22 tidy is clean on the three sources; win-debug
  (MSVC) builds crd-net and passes `[wide-multiply]`, uncompiled by CI since a1a3603a.

## Next

1. CI: rerun job 145088139929 once 47342913403 ends; read the first finished run holding 6706bc9c to this batch (MSVC,
   ARM64, clang-cl, the stream fuzzer's MSVC build); build `[wide-multiply]` and crd-net on win-clang-cl.
2. The bulk gap: the four per-packet bodies (`write_packet`, `write_streams`, `send_on_slot`, `write_frames`, 33M
   self) and `pending`'s walk in `write_streams`; `pace` twice a datagram, the 13 `data_path` calls, the copy into the
   send buffer, then the server's wakes (16 a MiB against msquic's 3.4).
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
