# 2026-12-05: NET-PATH, the server's sleeps against msquic's under one client, and the blast board with trains

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 (linux-gcc-release at HEAD); no cloud machine.
**CI:** nothing to fix: 47436293543's only failure is win-tidy (fixed by 523cb3f6), 6 jobs still run.

**Server sleeps, read per server and client** (the last batch's four `--cross --ack-frequency` boards, best rounds):
a crd-net server sleeps 4.8 to 7.7 times a MiB under crd-net's client and 5.5 to 6.4 under msquic's; msquic's server
3.2 to 3.9 under its own client and 3.1 to 3.6 under crd-net's paced one. The crd-net server's waits (8 to 11 a MiB)
never end on its timer and last about 26 us each. Under one client crd-net's server sleeps about twice as often as
msquic's, so 2026-12-04's cause (msquic's unpaced client delivering several trains a wake) is withdrawn; sender
changes still moved these waits (16 a MiB before version 11, 13 with 64-slot queues, 8 now), and two trains a turn
halved them (2026-12-04). msquic's server runs 1,628 to 1,717 MiB per CPU-second against crd-net's 1,694 to 1,851
under crd-net's client.

**The blast board with trains** (`[.udp-board]`, 400 thousand datagrams of 1200 bytes, 32 a send, one train each; two
runs of three rounds): the receiver opens with and without `coalesce_receive` and prints datagrams per message.

| arm | received of 400 thousand | receiver ns a datagram | datagrams a received message |
|---|---|---|---|
| io_uring, single | 348,652 to 394,924 | 366 to 407 | 1.0 |
| recvmmsg, single | 293,453 to 323,450 | 382 to 439 | 1.0 |
| io_uring, GRO | 331,904 to 351,264 | 126 to 140 | 32.0 |
| recvmmsg, GRO | 376,800 to 384,928 | 108 to 118 | 32.0 |

With trains the ring costs 19% more a datagram at the medians (133 against 111 ns) and loses 12 to 17% against 4 to
6%; without GRO it keeps its lead. The cause is not traced: the board counts slots, not waits or receive calls, its
wall includes the closing 200 ms wait after a loss, and it does not print the ring's granted buffers. The QUIC
board's ring on and off read 633 and 635 ms a GiB at the server (2026-12-05).

**Landed:** the coalesced arms and per-message counts (`test_udp_ring.cpp`; the name has no comma, which Catch2's
command line splits).

## Next

1. CI: 47436293543's six running jobs (MSVC, ARM64, win-debug, win-asan, the stream fuzzer's MSVC build, the
   `WSASendMsg` gather, the ring case on TSan, the turn case's time on win-public-checks); win-tidy on the first
   finished run holding 523cb3f6; the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Rotation (startup loss), carried whole: a ceiling return that keeps the tail drop's lesson without returning into a
   fuller queue; the drain rule re-measured (version 12/13 arms) with its owed tests; a spurious tail drop's undo;
   NewReno's window under a frame at 60 Hz and 100 us after a halving; the window unvalidated under the cap (RFC 9002
   7.8); the hold's preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows; BBR at most one
   batch in three; line cuts only on a body above 3% of the client's samples.
3. Bulk gap after it: the ring's train cost traced (first print `features().ring_buffers`, count receive calls and
   waits, and take the closing wait out of the wall), then its default with GRO chosen on the QUIC board in
   interleaved rounds; the server's sleeps by a means that does not cost the server what the client saves (two trains
   a turn, held to the turn burst the path drains); the client's 33 to 48 ms outside its calls.
