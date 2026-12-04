# 2026-12-04: NET-PATH, address compares folded and owed-ID scans skipped, and the per-packet ceilings measured

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the send bookkeeping](2026-12-04-net-path-send-bookkeeping.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and
win-clang-cl here; no cloud machine.

**CI:** 47342913403 ended: win-debug-scalar failed the registered DX12 curve case (job 145088139929, rerun now) and
win-public-checks was cancelled; nothing this track caused. 47398217053 (96bac4c6) is running.

## The cuts (all exact)

- `IpAddress ==` folds the sixteen bytes with XOR and OR, then compares family and scope. The defaulted compare was a
  sixteen-step byte loop (2.57M Ir in the client, about 110 a packet); GCC 13 now emits one 16-byte `pxor` with a
  reduction, Clang one `pcmpeqb`. It stays `constexpr` (two `static_assert`s).
- `QuicCids` keeps `m_local_owed`: set wherever a local ID becomes owed (`issue`, `local_settled`, `reannounce`),
  recounted wherever one stops (`local_sent`, `local_settled`, `abandon`); false proves none is owed, so `next_owed`
  (asked by every packet's `write_owed_ids`) returns without scanning. The cids fuzzer compares `local_owed()` with
  its own model after every operation.
- `owe_refreshes` asks a slot's controller first: a slot without one is never refreshable (`data_path`), which ended
  70 thousand `refreshable` calls a 32 MiB run on the three unused slots.

## Proof

- Callgrind, the 32 MiB bulk run, Ir outside jitterentropy's start-up: client HEAD 322.48M, this change 317.73M and
  318.76M (**-1.3%**); without `copy_in` (its `rep movsb` reads one Ir a byte, 33.5M) 289.0M to 284.2M and 285.2M.
  Server 223.93M to 218.32M (**-2.5%**).
- Board, five interleaved rounds against HEAD's relwithdebinfo binary: 1 MiB windows 702 against 703 MiB per
  CPU-second (client 1,255 against 1,259: level); fixed 64 KiB 449 against 442 (client 839 against 819, wall 702
  against 688).
- Debug suite 1,281 of 1,289 (8 skip), the 19 guards, LLVM 22 tidy clean on the three sources; replays clean and
  300 s libFuzzer (seed 37) clean on connection (13,157 runs) and cids (591,709). New test: each bit of each byte, the
  family and the scope alone make two addresses unequal; its tooth (the fold over 15 bytes) fails 16 of its checks.
- win-clang-cl builds crd-net-tests and passes `[wide-multiply]` and `[endpoint]` (7 cases, 60,479 assertions).

## The per-packet ceilings

A send's work outside `seal` is about 5,280 Ir a packet: `write_frames` outside `write_streams` 24.0M (1,020 a packet,
finding no control frame owed), `send_on_slot` outside `write_packet` 27.2M, `write_packet` outside `seal` and
`write_frames` about 39M. Line cuts move a few percent of that; reaching msquic's per-packet cost needs one answer for
"only stream data owed on one path" (each owed flag its bit, read once a packet) or the server's wakes and the
client's system time (0.25 against 0.14 s a GiB).

## Next

1. CI: read the rerun of 145088139929 and 47398217053 (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC build).
2. The bulk gap: the owed-frame mask for `write_frames` (the 24M ceiling), then the server's wakes (16 a MiB against
   msquic's 3.4) and the client's system time.
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
