# 2026-12-05: NET-PATH, a writer its send buffer holds asks for no ACK its flight draws

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release, linux-gcc-debug,
linux-clang-fuzz) and win-debug; no cloud machine. **CI:** nothing to fix: run 47478713343 passed.

**Starved-peer window, counted.** On the 200 ms asking row, 61 of the arm's 62 IMMEDIATE_ACKs (HEAD: 24 of 25) went
where the full 1 MiB send buffer refused the writer room; a 2 MiB or tuned 4 MiB buffer reads 723 ACKs, green. The
draft (8.1.1) asks at "the last data packet before an idle period"; a buffer-held writer is not idle (8.1).

**Landed.** `QuicStreamSet::writer_waiting(route)` (a count of waiting writers, walked only when non-zero) and
`QuicConnection::clocked_by_acks`: no last-data ask while more than the asked threshold's packets are in flight on the
path and the last packet that resent stream data is at least the threshold's packets back. Rows on the landed code
(10 Mbit/s, 2 ms each way, 64-packet first window, threshold 15), asking at every end / this:

| Send buffer, transfer | IMMEDIATE_ACKs | Server ACKs | B/s |
|---|---|---|---|
| 32 KiB, 4 MiB | 1,952 / 1 | 1,985 / 550 | 1,202,255 / 1,208,297 |
| 64 KiB, 4 MiB | 1,896 / 1 | 1,945 / 327 | 1,199,375 / 1,209,689 |
| 8 KiB (6 packets), 1 MiB | 649 / 509 | 660 / 526 | 1,194,041 / 1,198,797 |
| 128 KiB, 1 MiB, losses | 100 / 4 | 179 / 122 | 1,197,306 / 1,199,035 |
| 128 KiB, 4 MiB, losses | 127 / 6 | 339 / 273 | 1,207,110 / 1,207,499 |

The 8 KiB row's 140 fewer asks are inferred to be ends under a threshold below 6. The ask case's rows are equal to
the byte but the 200 ms one: 704 to 698 ACKs, 25 to 23 asks, 1,064,127 to 1,064,462 B/s.

**Open trade (window arm still held).** Read with the window arm: without the repair clause the 200 ms row reads 717
ACKs and 1,070,925 B/s, with it 777 and 1,067,081 (its ends follow repairs within its threshold of 31), while the
128 KiB rows read 1,189,491 and 1,201,783 without it. The clause gains 0.5 to 0.8% there and costs this row 60 ACKs
and 0.36%: what separates those ends is the next batch's question.

**Proof.** A new `[ack-frequency]` case holds the three regimes; a stream-set case holds `writer_waiting`; the
stream-set fuzzer gains "a write that took less waits on its route". Five mutations each fail (never clocked, no
flight bound, no repair clause, no writer condition, a count never raised). linux-gcc-debug crd-net-tests 1,305 cases,
the netns cases and 19 guards pass; both corpora replay clean; libFuzzer 300 s, seed 59: quic-stream-set 784,338 and
quic-connection 13,819 runs clean; win-debug (MSVC) passes the 13 changed and `[ack-frequency]` cases; LLVM 22.1.8
tidy clean; clang-format 22 changes no added line. Arm: `arms/2026-12-05-window-starved-peer-v2-with-ack-clock.diff`.

## Next

1. CI: the first run holding this commit (MSVC, ARM64, ASan, TSan on the two new cases), the ring case on TSan, the
   board check's time on hosted public-checks, win-debug-scalar's DX12 curve case.
2. `clocked_by_acks` reads the newest ask's threshold; while it is unacknowledged the peer may keep an older, larger
   one: bound it by the largest in flight (as the PTO's delay is), with a case lowering the ask at a held end.
3. Bulk gap batch two: the open trade above; the unbounded shape's counts and the fewest follow-ups per block that
   clear the stall; then the written ACK rule (flag deleted, lost-report case reshaped with teeth, the design doc's
   5 to 8% re-measured), the second 1 MiB run, a lossy netem row and the split row; `pace` only above 3%.
4. Carried: the startup-loss turn (750 us and 500 us hosts' first slow start), BBR within one in three, the
   jittered-host gap, SCReAM's seed 2 rows; the poll set's first tail after a sleeping `WSAPoll`, its 1-idle timer
   cost and wake latency; macOS sub-millisecond waits; a coarse host's fair share; the single-datagram-loss response.
