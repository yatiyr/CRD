# 2026-12-05: NET-PATH, a writer its send buffer holds asks for no ACK its flight draws

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release, linux-gcc-debug,
linux-clang-fuzz) and the win-debug database for tidy; no cloud machine. **CI:** nothing to fix: run 47478713343 has
no failed job (win-asan shard 2 and linux-gcc-debug still running).

**Starved-peer window, counted.** On the 200 ms asking row, 61 of the arm's 62 IMMEDIATE_ACKs (HEAD: 24 of 25) went at
ends where the writer was refused room by the full 1 MiB send buffer. A 2 MiB buffer or a tuned 4 MiB limit: 723 ACKs,
1 or 2 asks, the check green. The draft (section 8.1.1) asks at "the last data packet before an idle period"; a writer
the buffer holds is not idle, as a sender its window holds is not (8.1).

**Landed.** `QuicStreamSet::writer_waiting(route)` (a count of waiting writers, walked only when non-zero) and
`QuicConnection::clocked_by_acks`: the last-data ask is skipped while more than the asked threshold's packets are in
flight on the path and the last packet that resent stream data was at least the threshold's packets back (its ACK
frees the buffer's front). Rows (10 Mbit/s, 2 ms each way, 64-packet first window, threshold 15; HEAD, then this):

| Send buffer, transfer | IMMEDIATE_ACKs | Server ACKs | B/s |
|---|---|---|---|
| 32 KiB, 4 MiB | 1,952 / 1 | 1,985 / 550 | 1,202,255 / 1,208,297 |
| 64 KiB, 4 MiB | 1,896 / 1 | 1,945 / 327 | 1,199,375 / 1,209,689 |
| 8 KiB (whole flight), 1 MiB | 649 / 509 | 660 / 526 | 1,194,041 / 1,198,797 |
| 128 KiB, 1 MiB (losses) | 100 / 4 | 179 / 122 | 1,197,306 / 1,199,035 |
| 128 KiB, 4 MiB (losses) | 127 / 6 | 339 / 273 | 1,207,110 / 1,207,499 |

Without the repair clause the 128 KiB rows moved 1,189,491 and 1,201,783. The ask case's rows are equal to the byte
but the 200 ms one: 704 to 698 ACKs, 25 to 23 asks, 1,064,127 to 1,064,462 B/s.

**Starved-peer window, still held.** With the clock rule and no repair clause it passed (717 ACKs, 1,070,925 B/s);
with the repair clause it reads 777: most of its buffer-held ends follow a repair within 15 packets, which rightly ask.

**Proof.** A new `[ack-frequency]` case holds the three regimes; a stream-set case holds `writer_waiting` (room,
refusal, send without ACK, pinned route, ACK, reset); the stream-set fuzzer gains the oracle "a write that took less
waits on its route". Five source mutations each fail: never clocked, no flight bound, no repair clause, no writer
condition (2 cases), and a count never raised. linux-gcc-debug crd-net-tests 1,305 cases (41,156,628 assertions), the
netns cases and 19 guards pass; both corpora replay clean; libFuzzer 300 s each, seed 59: quic-stream-set 784,338
runs, quic-connection 13,819 runs, clean. LLVM 22.1.8 tidy reads the four changed sources clean; clang-format 22
changes no added line. Arms: `~/cerid-track-c-build/arms/2026-12-05-window-starved-peer-v2-with-ack-clock.diff`.

## Next

1. CI: run 47478713343's two running jobs; in the first run holding them, the ring case on TSan, the board check's
   time on hosted public-checks, and win-debug-scalar's DX12 curve case.
2. Bulk gap batch two: the starved-peer window's repair-held ends separated from the credit stall (or the window
   landed with the send buffer tuned above it, with teeth); then the written ACK rule (flag deleted, lost-report case
   reshaped with teeth, the design doc's 5 to 8% re-measured), the second 1 MiB run, a lossy netem row and the split
   row; `pace` only above 3% of the client.
3. Rotation (startup-loss turn next): the 750 us and 500 us hosts' first slow start; BBR within its one-in-three rule;
   the jittered-host gap; SCReAM's seed 2 rows on HEAD.
4. The rotation's other items: the poll set's first tail after a sleeping `WSAPoll`, its 1-idle timer cost and wake
   latency; the macOS sub-millisecond waits; a coarse host's fair share; the single-datagram-loss response.
