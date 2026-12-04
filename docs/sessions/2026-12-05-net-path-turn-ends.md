# 2026-12-05: NET-PATH, why the client's turns end, and whole trains measured

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and win-tidy here; no cloud machine.

**CI, ours:** 47436293543's win-tidy failed: c5365799's `require_pattern` streamed a `FAIL` message, which
`bugprone-exception-escape` follows from four hosts' noexcept `on_service`. It now reports by a decomposed `CHECK` (the
byte against the pattern's) and `REQUIRE` (its offset against the read's end). The pinned tidy (build/win-tidy) failed
test_quic_client's object before and builds `crd-net-tests` after (its twelve users rebuilt); teeth: a corrupted pattern
fires both with their values; 447 cases pass on linux-gcc-release. Its other jobs: 8 passed, 13 running.

**Why the client's turns end** (scratch tally, not landed: each `drain()` that pushed, by the `gate_data` branch that
ended it; one 1 GiB run, tuned windows): at 64 KiB 11,509 turns, the pacer 88.1%, the window 11.3%, flow control 2
turns; at 1 MiB 10,355, the pacer 81.6%, the window 18.3%. A pacer turn sends 66.4 and 66.6 datagrams (a full train and
a partial one), its next release 15.4 and 14.2 us away. With `--fixed-windows` at 64 KiB the send buffer ends them (dry
30%, credit 9%): msquic doubles a stream's window while it drains within a smoothed RTT (`stream_recv.c`), with no
switch, so that row (crd-net 497, msquic 822 MiB per CPU-second) holds crd-net alone. msquic paces nothing under a 1 ms
smoothed RTT (`QUIC_MIN_PACING_RTT`).

**Whole trains a turn** (scratch, not landed): the pacer let a turn finish its last train, bounded by the burst (bounded
only by 44 datagrams the loopback lost at train offsets and the cap fell to 10 datagrams). Two five-round runs against
HEAD's binary: 64 KiB 754 and 739 against 751 and 771, messages 37 against 32 to 34 datagrams; 1 MiB 783 and 764
against 785 and 766, 41 and 32 against 34 and 33. Fuller trains gain nothing (the second 64 KiB run 4% under); the
simulator grid was not run. Board today: tuned 64 KiB crd-net 740, msquic 808 (1.09); 1 MiB 806 and 811.

**Landed:** `quic_board.py` takes the arms in reverse every other round (unit test; teeth: a fixed order fails it), and
its and msquic's program's text say `--fixed-windows` holds crd-net alone. `crd-net-quic-board-check` takes 9.1 s on
linux-gcc-public-checks binaries (the one lane that builds it) and 10.3 s on release, against 300 s.

## Next

1. CI: win-tidy on the first hosted run holding 523cb3f6; 47436293543's running jobs (MSVC, ARM64, clang-cl, the stream
   fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on Linux and TSan, the turn case's time on
   win-public-checks); the board check's time on the hosted public-checks runner; win-debug-scalar's DX12 curve case.
2. Rotation (startup loss): the 60 Hz 256 KiB rows' window under one frame after a halving (60 s); version 12 again with
   the shrinking-queue case and the loopback board; the drain rule's 60 Hz collapse and its owed tests (a `Flow` pair,
   the sampler edges, the 50 us oracle with a red arm), the version 11 pin beside version 12's; the hold's two
   preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows.
3. Bulk gap: the 64 KiB ramp (740 against 806 at 1 MiB, msquic flat) and its 36 to 40 reductions a GiB against 22 to
   32; whether arm order biased earlier boards (only the alternation landed); the server's ACKs to msquic's client (16
   a MiB against 9 to 10); the blast board with trains (GRO printed) and the ring's blast loss; the client's 33 to 48 ms
   outside its calls.
