# 2026-12-05: NET-PATH, a short loss's train cap above a turn's drain refills the queue, measured and held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch (two bulk-gap batches came before it).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release); no cloud machine. **CI:** nothing to fix: 47436293543's only failure is win-tidy (fixed by
523cb3f6), five jobs still run; 47454871345 (5e31f38e) is pending.

**New oracle:** the executor case's trace now joins each train lesson with the bottleneck queue at its packets' send
instant and the drops there (kept outside the tree with the arm below).

**Cause at 750 us (version 11, 1 Gbit/s, 100 us each way, 512 KiB queue):** of the 544 drops, 186 are the probe's
(its drain's loss is taken as the probe's answer). Each later lesson is a short loss on a queue already 400 to 430 KB
deep at the train's send instant, so its offset measures the queue's free space. The cap it leaves (120,704, 113,344
and 97,152 bytes a 750 us turn) stays above what the link drains a turn (93,750), so the queue refills until the
loss is seen, six turns later (4.2 ms of queue): 152, 115 and 91 drops at 13 to 25 a turn. The tail drop's next loss
erases the ceiling each time, so no ceiling return took part.

**Arm (version 14, not landed):** a short loss's cap held to a turn's delivery (the largest delivery rate sample of
this round or the last, times the measured turn, in whole datagrams, at least the initial window). Executor, 32 MiB,
version 11 against 14 (rate MB/s, drops):

| host | 11 | 14 |
|---|---|---|
| 50 us | 120.17, 344 | same |
| 500 us | 123.11, 309 | 120.33, 289 |
| 500 us, 5% jitter | 119.80, 239 | 119.95, 362 |
| 750 us | 119.99, 544 | 120.47, 372 (later events 2, 25 and 7 drops) |
| 1 ms | 119.97, 61 | same |
| 60 Hz | 11.90, 218 | 11.88, 131 |
| 60 Hz, 5% jitter (128 MiB) | 9.96, 269 | 11.96, 244 |

Held: 750 us still drops 372 against the 50 us host's 344, and the 500 us hosts regress. Traced from the same arm:
the exact host's cap is left at 61,824 bytes a turn every time (version 11: 61,824 to 70,656), just under the
62,500 a turn drains, so it sends under the link (2.3% of rate); the jittered host's measured turn is its shortest
gap, so its cap falls to 58,880 and 60,352, under the mean turn's drain, and the probes that grow it back lose in
their drains twice more (five events against three: 362 drops). The 60 Hz jittered row is not a fix: version 11's
collapse lesson (a cap of 16,192 bytes) is a loss declared at an empty queue with no drop at the bottleneck, so a
spurious loss, and version 14's run never reaches it (its trajectory differs from 2.6 s on). The first event (186
drops) needs the drain rule's congestion reading too, a second variant not run. This is the fourth held startup-loss
batch in a row (the drain, ceiling-return and tail-drop batches of 2026-12-05 held theirs). Kept in
`~/cerid-track-c-build/arms/`: `2026-12-05-v14-short-loss-cap-to-turn-drain-and-queue-trace.diff` and the join,
`2026-12-05-queue-join-qan.py`.

## Next

1. CI: 47436293543's five running jobs (MSVC, ARM64, win-debug, win-asan, the stream fuzzer's MSVC build, the
   `WSASendMsg` gather, the ring case on TSan, the turn case's time on win-public-checks); win-tidy on the first
   finished run holding 523cb3f6; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches): the ring's train cost traced (print `features().ring_buffers`, count receive calls and
   waits, take the closing wait out of the wall), then its default with GRO on the QUIC board in interleaved
   rounds; the server's sleeps without costing the server what the client saves; the client's 33 to 48 ms outside
   its calls.
3. Rotation after it: the 60 Hz collapse's spurious loss (a loss declared on an empty queue teaches the cap 16,192
   bytes) and a spurious tail drop's undo; the cap held to a turn's drain with a reading that can pass the rate sent
   and a turn that is not the shortest gap (the 500 us rows), then with the drain rule (v13) as one composite, and
   the drain rule's owed tests (a `Flow` pair, the sampler edges, the 50 us oracle with a red arm, the version 11
   pin beside the new one's); a ceiling return that keeps the tail drop's lesson without returning into a fuller
   queue; NewReno's window under a frame at 60 Hz and 100 us after a halving; RFC 9002 7.8's unvalidated window; the
   hold's preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows; BBR at most one batch in
   three; line cuts only on a body above 3% of the client's samples.
