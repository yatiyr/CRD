# 2026-12-05: NET-PATH, the jittered 60 Hz collapse was the fixture reading a turn's arrivals reversed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-loss batch (two bulk-gap batches came before it).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here
(linux-gcc-release, linux-gcc-debug, win-debug's database for tidy); no cloud machine. **CI:** nothing to fix: 47460233964 has no failed job (win-asan
shard 2 still running); 47477876727 (2acdc83f) is pending. GitHub's main reads 2acdc83f, one docs commit behind GitLab.

**Cause.** The collapse lesson ([last startup-loss note](2026-12-05-net-path-cap-over-turn-drain.md)) is packet 40,075,
the 12th datagram (train offset 16,192) of a 60 Hz frame of about 140, sent at 6,435.716 ms. Traced with the bottleneck's
drops, the client's sends and the server's tracker: no queue drop that frame; the server read the frame at its next turn
as 40,064 to 40,074 in order, then the rest reversed (the last one first), and 40,075 last. It was 128 behind the largest
read, and it did not open: the server's `packets_dropped` went 0 to 1 at that datagram (observed). Inferred, not
printed: its packet number was 1 byte long (the server's floor sat 35 below it, so RFC 9000 section 17.1's minimum
length), which 128 behind decodes outside its window (appendix A.3). The fixture's `Net::run_at` took due flights in array order and moved the last into each one taken, so a turn's
arrivals after the first one moved came reversed. A link and a host's socket queue deliver in arrival order. The engine
is right: the sender's length is RFC-correct, and no packet number change or train-cap change is made for this.

**Fix.** `take_due` (quic_connection_fixture.hpp) takes the earliest due flight, the first enqueued at a tie; `Net`
and `test_quic_server.cpp`'s fixture both use it (the client fixture already kept send order; the fuzzers' orders are
the fuzzer's choice and stay). Tests: a case delivers 300 flights due in one turn plus an earlier jittered one in order
(red on the array-order rule: the first taken was 0, not 300), the one guard in the tree with teeth; the executor case
now checks that every datagram the server reads opens, which the old order failed only on the unlanded 128 MiB row
(2 unopened), so at 32 MiB it guards without teeth (the 128 MiB row is not landed for its debug time).

**Executor rows, release, version 11 (old order, then ordered): MB/s, drops, reductions.** 50 us, 500 us, 500 us 5%
jitter, 750 us, 1 ms, exact 60 Hz and jittered 60 Hz at 32 MiB are identical to the digit (120.17/344/3, 123.11/309/3,
119.80/239/3, 119.99/544/3, 119.97/61/1, 11.90/218/3, 11.98/104/1): order alone changed nothing else there. Jittered
60 Hz over 128 MiB (handshake on exact timers): 9.96/269/3 before, 11.91/428/5 after (95.3% of the link). A real
loss of that datagram is answered: the path dropping the frame's 12th, 1st or 61st datagram instead moves 11.87, 11.85
and 11.86 (442, 452, 438 drops). The Remaining item for that row closes;
its [ceiling-return](2026-12-05-net-path-ceiling-return.md) and
[tail-drop](2026-12-05-net-path-tail-drop-ceiling.md) arms answered a fixture loss.

**Proof.** linux-gcc-debug: 19 of 19 guards; crd-net-tests 1,292 of 1,300 cases pass, 8 skipped, none
failed (41,105,073 assertions); clang-format clean on the added lines; LLVM 22 tidy clean on the three test sources
(the new case's constant made `static`, rerun). Trace kept outside the tree:
`~/cerid-track-c-build/arms/2026-12-05-fixture-reverse-arrival-trace.diff`.

## Next

1. CI: 47460233964's win-asan shard 2; 47477876727; in the first run holding them, the ring case on TSan, the board
   check's time on hosted public-checks, win-debug-scalar's DX12 curve case.
2. Bulk gap (two batches): the written ACK rule's two unread reds (the asking row's transfer size nudged on both
   engines, the SCReAM aware run's after-bytes per handover phase), re-read first on the ordered fixture; the executor
   check as a fixed window sweep at 90%, shown red on version 10; then the flag deleted, the lost-report case reshaped,
   the second 1 MiB run, a lossy netem row and the split row; then `pace` if above 3% of the client.
3. Rotation (other item): ACK_FREQUENCY default: the five asking failures, the grid's `ack_every` arm, a release round
   with `--ack-frequency`, the CPU clause against msquic's ACK rate.
4. Startup-loss chain, re-read on the ordered fixture before another arm: the four held arms' rows (v12 to v14), a
   spurious tail drop's undo, the cap held to a turn's drain, the drain rule's owed tests, NewReno's window under a
   frame at 60 Hz, RFC 9002 7.8's unvalidated window, the hold's preconditions, the Prague sub-millisecond arm, the
   bottleneck fixture's 1 ms rows, a ceiling return that keeps the tail drop's lesson (the `Trains` case's 16 KB
   answer); BBR at most one batch in three; the split link's wall rate.
5. Carried: jittered hosts about 8% under exact; the saved ACK arm's cleanup (drop its PTO hunk, keep `Log::carry()`'s
   `eliciting`); line cuts only on a body above 3% of the client's samples.
