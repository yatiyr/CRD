# 2026-12-05: NET-PATH, a drain's loss read against a turn's delivery, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss item (two bulk-gap batches came before it).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release); no cloud machine. No engine change landed. The arm is kept outside the tree
(`~/cerid-track-c-build/arms/2026-12-05-v12-drain-outran-turn.diff`, its harness `2026-12-05-v12-harness.diff`).
**CI:** nothing to fix: 47398217053 (96bac4c6) has no failed job (9 still running); 47423408683 (e3d535db) is pending.

## The reading the drain-separator note lacked (temporary counters, removed)

At each drain loss short of the length proven before the growth, that length over the bytes the path delivered in a
host turn (the round's delivery rate times the measured turn): 750 us host 129,536 over 93,962 (1.38); 60 Hz rows
259,072 over 208,533 (1.24); the three 100 Mbit/s rows arm 2 cost, 13,200 over 12,400 to 12,700 (1.04 to 1.06); the
1 Gbit/s 100 us rows' avoidance drains 126,000 over 126,000 (1.00). Past a datagram it separates every row.

## The arm (congestion interface version 12)

The window controllers read the delivery rate sampler (largest sample of this round or the last). A drain's loss short
of the length before, where that length passes a turn's delivery by more than a datagram, is congestion; the cap and
its ceiling fall to that length. One binary, version 11 and 12 (`CRD_EXEC_V`, `CRD_GRID_V`):
- Executor case, 32 MiB: 750 us 544 to 335 drops (the 50 us host on that path: 344), 500 us 309 to 257 (123.1 to
  120.3 MB/s; 120.4 against 120.5 over 128 MiB, so the 32 MiB gap is the first slow start's), jittered 500 us 239 both,
  1 ms 61 to 55, 60 Hz 218 to 200 (11.90 to 11.50; 12.04 against 12.05 over 128 MiB).
- Grid with Prague, 600 rows: 20 change, none loses share (one +0.37 point), drops 2,026 fewer (G1 100 Mbit/s, 1 ms,
  1 ms turns, 64 KiB the only rise, 218 to 221). The version 11 arm equals the stored HEAD grid on all 400 rows.
- An eighth's margin over the turn moved no executor row and kept 7 grid rows' gains; not kept (no source for it).
- Not landed: the jittered 60 Hz host over 128 MiB moved 6.10 MB/s against version 11's 9.96.

## The jittered 60 Hz long run (traced: reductions, cap, ceiling, the path's and controller's bursts per 16 MiB)

The rule never fires there after the first slow start. Version 11 itself falls below the 90% its 32 MiB row checks:
its third reduction (6.47 s) loses at a train offset of 16,192 bytes, the cap falls to that, the bursts stand at
135 KB by the next 16 MiB and then regrow about 20 KB every 2 s (7.9 to 10.6 MB/s a 16 MiB, 208 KB a frame drains). Version 12's trajectory takes three avoidance reductions in 0.55 s
(windows 1.17 MB, 0.84 MB, 0.59 MB), the last with no ceiling left, and the path's burst sits at 44,160 bytes
(4.1 MB/s). The collapse is version 11's; the arm only changes the trajectory into it.

## Next

1. CI: 47398217053's remaining jobs, then the first finished run holding 6706bc9c through e3d535db (MSVC, ARM64,
   clang-cl, the stream fuzzer's MSVC build); win-debug-scalar's DX12 curve case in the next run whose tier has it.
2. The jittered 60 Hz long-run collapse (new Remaining item): a reduction's loss at a short train offset keeps the cap
   there; then land version 12 with its tests (a `Flow` pair, the sampler edges, the 50 us oracle with a red v11 arm).
3. Bulk gap, carried: the client's system time (0.25 against 0.14 s a GiB), the server's 8 waits a MiB against 3.4.
4. Carried: the hold's two preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows, and line
   cuts only on a profile body above 3% of the client's samples.
