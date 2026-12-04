# 2026-12-05: NET-PATH, a train cap's return to its ceiling, measured and held; version 11's answer pinned

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch (two bulk-gap batches came before it).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release, linux-gcc-debug); no cloud machine. **CI:** nothing to fix: 47398217053 (96bac4c6) ended green;
47436293543 (b4bf4bf6, the gather and ring changes) had no failed job at the batch's end, 19 still running.

## Cause of the jittered 60 Hz collapse (version 11 trace)

A reduction's loss at train offset 16,192 drops the cap there with the ceiling 219,328. The cap doubles back as a
probe with its drain (before 129,536); a second short loss in that drain is taken as the probe's: no reduction, the
cap 129,536, the ceiling gone, then a datagram a wait (7.87 MB/s, 129,536 bytes a frame against 208,533 drained).
Landed, tests only: a `Trains` case pins that answer (both window controllers, 56 assertions). Teeth: the rule below
at version 11 turns it red from the return's burst on (36,000 bytes, then 2 reductions, a halved window, cap 13,200).

## The arm (kept outside the tree: `arms/2026-12-05-v12-ceiling-return-with-v13-drain-and-trace.diff`)

Version 12: a return to the ceiling probes nothing (a train probes from the larger of the proven length and the
ceiling); a short loss there is a congestion event that keeps the ceiling, one past the re-proven length the probe's
answer that forgets it. Version 13 added 2026-12-05's drain rule on top.
- Executor, 128 MiB: jittered 60 Hz 9.96 to 11.92 MB/s (329 drops, 5 reductions, against 269 and 3); every other
  row's drops and reductions equal at 128 MiB (three rates differ in the sixth digit); the first variant left every
  32 MiB row identical. Version 13: 750 us 545 to 222 drops, 500 us 310 to 258, jittered 60 Hz 6.10.
- Grid, 600 rows with Prague, 10 s: 16 rows change, share sum +430, drops +14; four 60 Hz 256 KiB rows fall 0.18 to
  0.92 points (two rise 2.2 and 4.2). A first variant (the past-length loss a congestion event too) moved 62 rows,
  the worst -1.82 (NewReno, 1 Gbit/s, 1 ms turns, 128 KiB).
- Same rows over 30 and 60 s (45 rows): signs hold (Prague 100 us 73.4 to 68.5% at 60 s, CUBIC 1 ms 97.2 to 96.9,
  NewReno 100 us 63.9 to 66.2); version 11's own rows decay with length (NewReno 100 us 69.7, 64.4, 63.9%).
- Traced (Prague, 100 us, 60 s): every loss is a window loss at a train's end (offset 207,600 in a 262 KB queue);
  the halving leaves 155 KB, under one 208 KB frame. Version 12 changes only when the one-datagram return to 208,800
  goes out (all trains at once, not one probe), which moves where the next window loss lands (277 against 310 KB).
- Not landed: the gate (no coarse row more than 0.1 point under version 11) fails on rows that are window-limited and
  unconverged under version 11 itself.

## Next

1. CI: 47436293543's running jobs (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather,
   the new ring case on Linux and TSan, the turn case's time on win-public-checks); win-debug-scalar's DX12 curve
   case in the next run whose tier holds it.
2. Bulk gap (two batches): the server's sleeps (5,582 a GiB with the ring change, msquic's 3.4 waits a MiB), the
   msquic ratio in five rounds both orders at 64 KiB and 1 MiB, the ring's place by default with GRO, the client's
   time outside its calls.
3. Rotation after it: the 60 Hz 256 KiB rows' window under one frame after a halving (judged at 60 s), then version
   12 again with the shrinking-queue case and the loopback board; the drain rule's own 60 Hz collapse (check
   `outran_turn`'s turn, the shortest of the last gaps, against the mean on the jittered row), which met the 750 and
   500 us target (221 and 257 drops against the 50 us host's 344 over 32 MiB) and owes its tests (a `Flow` pair, the
   sampler edges, the 50 us oracle with a red arm); the new case then pins version 11 explicitly beside version 12's.
   Carried: the hold's two preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows, the
   ring's blast loss with trains, line cuts only on a body above 3% of the client's samples.
