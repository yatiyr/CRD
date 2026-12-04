# 2026-12-05: NET-PATH, why the client's turns end, and whole trains measured

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release); no cloud machine. **CI:**
47436293543 (b4bf4bf6): win-tidy failed, ours. c5365799's `require_pattern` streamed a `FAIL` message, which
`bugprone-exception-escape` follows from four hosts' noexcept `on_service` (test_quic_client, test_websocket,
test_qmux_host, test_qmux_http2). It now reports by decomposed `CHECK` and `REQUIRE` (the byte against the pattern's,
its offset against the read's end): the pinned tidy in build/win-tidy failed test_quic_client's object before and
passes all six users' objects after; 447 cases (streams, QMux, WebSocket, QUIC client, connection, congestion) pass
on linux-gcc-release. Its other jobs: 8 passed, 13 still running.

## Why the client's turns end (scratch tally, not landed)

The host counted each `drain()` that pushed datagrams by why the connection's last `send()` gave nothing (the branch of
`gate_data`); one 1 GiB board run (offload, tuned windows):

| first window | turns | pacer | window | flow control | data ran out | datagrams per pacer turn | its next release |
|---|---|---|---|---|---|---|---|
| 64 KiB | 11,509 | 88.1% | 11.3% | 2 turns | 0.6% | 66.4 | 15.4 us away |
| 1 MiB | 10,355 | 81.6% | 18.3% | 0 | 0.1% | 66.6 | 14.2 us away |

So credit never ends a tuned turn, and a turn of 66 datagrams is one full train and a partial one. With
`--fixed-windows` at 64 KiB the send buffer ends them instead (data ran out 30%, credit 9%, pacer 51%): msquic doubles a
stream's window while the stream drains it within a smoothed RTT (its `stream_recv.c`), with no switch to hold it, so
the fixed row (crd-net 497 against msquic 822 MiB per CPU-second) holds crd-net's ends alone. msquic also paces nothing
under a 1 ms smoothed RTT (`QUIC_MIN_PACING_RTT`), so its trains are its send batches.

## Whole trains a turn (scratch, not landed)

The pacer let a turn's last train run to a whole train (the burst, so the learned train cap bounds it), the debt
repaid before the next release. Bounded only by the 44-datagram train, the loopback lost at train offsets and the cap fell
to 10 datagrams (638 against 776). Bounded by the burst, five interleaved rounds against HEAD's binary:
64 KiB 754 (median 725) against 751 (735), messages 37.1 against 31.6 datagrams; 1 MiB 783 (726) against 785 (722),
41.0 against 34.3; server sleeps 7.6 and 7.4 against 7.7 and 7.1 a MiB. Fuller trains move neither end: the lever is
closed. Board today: tuned 64 KiB crd-net 740, msquic 808 (1.09), crossed 772 and 747; 1 MiB 806, 811 (1.01), 799, 751.

## Landed

`quic_board.py` runs every other round in reverse arm order (unit test; teeth: the fixed order fails it), and its and
msquic's program's text state that `--fixed-windows` holds crd-net alone. `crd-net-quic-board-check` takes 9.1 s on
linux-gcc-public-checks binaries (the only lane building it) and 10.3 s on release, against its 300 s timeout.

## Next

1. CI: win-tidy on the next run holding this fix; 47436293543's running jobs (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather,
   the ring case on Linux and TSan, the turn case's time on win-public-checks); win-debug-scalar's DX12 curve case.
2. Rotation (startup loss): the 60 Hz 256 KiB rows' window under one frame after a halving (judged at 60 s); version 12
   again with the shrinking-queue case and the loopback board; the drain rule's 60 Hz collapse and its owed tests (a
   `Flow` pair, the sampler edges, the 50 us oracle with a red arm), the version 11 pin beside version 12's; the hold's
   two preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows.
3. Bulk gap after it: the 64 KiB ramp (crd-net 740 at 64 KiB against 806 at 1 MiB, msquic flat), its 36 to 40 reductions a
   GiB against 22 to 32; the server's ACKs to msquic's client (16 a MiB against 9 to 10); the blast board with trains (GRO
   printed) and the ring's blast loss; the client's 33 to 48 ms outside its calls.
