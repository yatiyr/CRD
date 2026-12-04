# 2026-12-04: NET-PATH, address compares folded and owed-ID scans skipped, and the per-packet ceilings measured

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the send bookkeeping](2026-12-04-net-path-send-bookkeeping.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and
win-clang-cl here; no cloud machine.

**CI:** 47342913403 ended: win-debug-scalar failed the registered DX12 curve case (job 145088139929, rerun now).
win-public-checks hit its 300-minute limit in its test step at test 9,794 of about 11,584 (GitHub refuses a rerun):
the runner ran twice as slow throughout (the tests both runs reached: 13,232 s against 6,599 in 47262679732, FFT, AMG
and crypto cases too), and this track's turn case "a connection an executor serves once a turn ..." went from 64 to
586 s (322 lines of congestion tests landed between the two runs). The case takes 68 s on linux-gcc-debug and 258 s on
win-debug here: its cost is this track's to cut (Next 1). 47398217053 (96bac4c6) is running.

## The cuts (all exact)

- `IpAddress ==` folds the sixteen bytes with XOR and OR, then compares family and scope. The defaulted compare was a
  sixteen-step byte loop (2.57M Ir in the client, about 110 a packet); GCC 13 now emits one 16-byte `pxor` with a
  reduction, Clang one `pcmpeqb`. It stays `constexpr` (two `static_assert`s).
- `QuicCids` keeps `m_local_owed`: set wherever a local ID becomes owed (`issue`, `local_settled`, `reannounce`),
  recounted wherever one stops (`local_sent`, `local_settled`, `abandon`); false proves none is owed, so `next_owed`
  (asked by every packet's `write_owed_ids`, 1.97M to 1.17M Ir) returns without scanning. The cids fuzzer, whose
  operations cover every mutating `QuicCids` call, compares `local_owed()` with its own model after each one.
- `owe_refreshes` asks a slot's controller first: a slot without one is never refreshable (`data_path`), which ended
  the unused slots' turns of the refresh loop at their first term.

## Proof

- Callgrind, the 32 MiB bulk run, Ir outside jitterentropy's start-up: client HEAD 322.48M, this change 317.73M and
  318.76M (**-1.2% to -1.5%**, the runs 0.3% apart); without `copy_in` (33.5M Ir for 33.5M bytes: read as `rep movsb` counted per byte, not verified) 289.0M to 284.2M and 285.2M.
  Server 223.93M to 218.32M (**-2.5%**).
- Board, five interleaved rounds against HEAD's relwithdebinfo binary: 1 MiB windows 702 against 703 MiB per
  CPU-second (client 1,255 against 1,259: level); fixed 64 KiB 449 against 442 (client 839 against 819, wall 702
  against 688).
- Debug suite 1,281 of 1,289 (8 skip), the 19 guards, LLVM 22 tidy clean on the three sources; replays clean and
  300 s libFuzzer (seed 37) clean on connection (13,157 runs) and cids (591,709). New test: each bit of each byte, the
  family and the scope alone make two addresses unequal; its tooth (the fold over 15 bytes) fails 16 of its checks.
- win-clang-cl and win-debug (MSVC) build crd-net-tests and pass `[wide-multiply]` and `[endpoint]` (7 cases).
- `m_local_owed`'s teeth: without its set in `issue` the cids corpus replay fails; without the one in `reannounce`
  240 s of fuzzing fails, and that input (`d617b5bd...`) joins the corpus, which replays clean on the change.

## The per-packet ceilings

A send's work outside `seal` is about 5,280 Ir a packet: `write_frames` outside `write_streams` 24.0M (1,020 a packet,
finding no control frame owed), `send_on_slot` outside `write_packet` 27.2M, `write_packet` outside `seal` and
`write_frames` about 39M. Line cuts move a few percent of that; reaching msquic's per-packet cost needs one answer for
"only stream data owed on one path" (each owed flag its bit, read once a packet) or the server's wakes and the
client's system time (0.25 against 0.14 s a GiB).

## Next

1. CI: cut the turn case's cost (68 s Linux debug, 258 s win-debug, 586 s on the slow public-checks runner) without
   dropping a row's claim; read the rerun of 145088139929 and the first finished run holding 6706bc9c to this
   batch's commits (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC build).
2. The bulk gap: the owed-frame mask for `write_frames` (the 24M ceiling); `pending`'s walk in `write_streams`,
   `pace` twice a datagram and the 13 `data_path` calls; the copy into the send buffer (wall time msquic's lent
   buffers do not pay); then the server's wakes (16 a MiB against msquic's 3.4) and the client's system time.
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
