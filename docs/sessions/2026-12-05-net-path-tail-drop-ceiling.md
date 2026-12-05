# 2026-12-05: NET-PATH, a tail drop's later losses forget the train cap's ceiling, measured and pinned

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch (two bulk-gap batches came before it).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release, linux-gcc-debug); no cloud machine. **CI:** nothing to fix: 47436293543's one failure (win-tidy)
is 523cb3f6's; the runs holding it were cancelled by newer pushes and 47449126650 (70ee419c) is pending.

**Cause found.** A short loss lowers the cap and keeps the length proven before as its ceiling. A full queue's tail
drop loses the rest of that train too, and the next of those losses, at or past the lowered cap, is taken as a probe's
answer, which forgets the ceiling (`teach_train`). Traced (version 11): 13 of the 14 ceilings set over the executor
case's six transfers went at the same instant (2 of 3 on the jittered 128 MiB row), 56 of 115 over the ten 60 Hz
256 KiB `Flow` rows in 20 s. A spurious tail drop's undo restores the cap from that ceiling, so it stays lowered.
The arms of 2026-12-05 were measured with that erasure, so their figures (11.92 and 6.10 MB/s) are stale.

**60 Hz 256 KiB rows over 60 s (version 11, per frame):** NewReno at 100 us is window-bound (2,163 of its 2,182
frames under a 208 KB frame have a window under it, mean 196 KB); at 10 and 20 ms the train cap bounds them (1,817 and
1,891 frames; cap mean 204 and 200 KB) while the window averages 8.5 and 20.3 MB, unvalidated. The 64 and 128 KiB
rows' 30.4% and 60.9% are the queue over a frame (31.5% and 62.9%): no window rule moves them. Version 11's own spread
over three path offsets (0, 7 and 13 us) is under 0.5 point except NewReno at 1 ms (86.5 to 83.6%).

**The fix measured (version 12, a short loss's lesson covering its train and the trains sent before it, as a probe's
covers its period), not landed:** the jittered 60 Hz 128 MiB row 9.96 to 12.04 MB/s; but the 600-row grid (with
Prague, 10 s) changes 138 rows, drops +8,836 (60 Hz 512 KiB rows 889 to 1,309), Prague at 60 Hz and 100 us 81.9 to
69.7%, CUBIC 90.1 to 81.5%, NewReno at 1 Gbit/s, 100 us and 1 ms turns with 128 KiB 94.8 to 89.9%; over 60 s CUBIC at
60 Hz and 100 us 87.2 to 81.4%, under version 11's family minimum. Executor rows: 750 us 544 to 612 drops, jittered
500 us 239 to 420, 60 Hz 104 to 293: the drops came with the returns to the whole ceiling (the queue at a return was
not measured). Kept in `~/cerid-track-c-build/arms/`: `2026-12-05-v12-tail-drop-lesson.diff` and the per-frame trace
case and switches, `2026-12-05-trace60-harness-and-trace.diff`.

**Landed (tests only):** a `Trains` case pins version 11's answer for both window controllers: a tail drop and a later
train's loss leave one congestion event, the cap 13,200 bytes and no ceiling (nine rounds, then a datagram), and a
spurious tail drop's undo leaves the cap lowered (36 assertions; teeth: the fix turns it red, 26,400 against 13,200).

## Next

1. CI: win-tidy on the first finished run holding 523cb3f6; 47436293543's running jobs (MSVC, ARM64, clang-cl, the
   stream fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on Linux and TSan, the turn case's time on
   win-public-checks); the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches, carried from the last Next): the 64 KiB ramp and its reductions a GiB, arm-order bias in
   earlier boards, the server's ACKs to msquic's client, the blast board with trains and the ring's blast loss, the
   client's time outside its calls.
3. Rotation after it: a ceiling return that keeps the tail drop's lesson without returning into a fuller queue (return
   to the ceiling the drain proves, not at once), then re-measure the drain rule (version 12/13 arms) on it with the
   shrinking-queue case and the loopback board, and land it with its owed tests (a `Flow` pair, the sampler edges, the
   50 us oracle with a red arm, the version 11 pin beside the new one's); a spurious tail drop's undo; NewReno's window
   under a frame at 60 Hz and 100 us after a halving; the window unvalidated under the cap (RFC 9002 7.8's item);
   carried: the hold's preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows, BBR at most
   one batch in three, line cuts only on a body above 3% of the client's samples.
