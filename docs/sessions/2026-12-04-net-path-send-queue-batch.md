# 2026-12-04: NET-PATH, a QUIC host's send queue holds what one call of a flush carries

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the bulk gap's structural lever (the server's wakes), per the standing
operator note. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY
DEFERS!" WSL2 (linux-gcc-release, -debug), win-debug and win-clang-cl here; no cloud machine. **CI:** nothing to fix:
47398217053 (96bac4c6) has no failed job (13 passed, 9 running); 47419879668 (4b5f7412) is pending.

## Measured first (temporary per-turn counters, not committed)

- Per send instant of the sender: in flight before it, bytes of the last instant, whether every byte of the last
  instant was acknowledged before it. Nothing in flight at an instant's start fires 0.1% to 0.4% of instants on the
  500 us and 50 us polled hosts and 0.2% to 0.4% on the board; "the last instant drained" fires 44% to 70% on both.
  Neither separates the board from the polled hosts, so no second-train gate was written.
- The board has moved since the two-trains note: from version 11 its sender (turns 50 to 110 us) passes a train at its
  rate and bursts 114 KB an instant (about 80 datagrams), so its turn is coarse and two trains already go. The host's
  64-slot queue filled mid-instant, so `drain` flushed once and the rest left in a second call: 2.7 messages an
  instant, the server woke about twice an instant, 13 times a MiB.

## Change

`kSendQueueBatch` (io_loop.hpp, 2 x kMaxTrainDatagrams, the flush's per-call batch, one owner) is now the default
`send_slots` of `QuicClientConfig` and `QuicServerConfig`, so an instant of two longest trains leaves in one call.
A test holds both defaults and proves 128 datagrams in two trains flush in one call from a full default queue.

## Board (`quic_board.py --workload bytes`, five interleaved rounds, both ends MiB per CPU-second)

- 1 MiB windows, 128 against HEAD's 64: 805 against 722 (medians 762, 715), then the reverse order 816 against 745
  (791, 724); wall 1,551 against 1,332 and 1,543 against 1,377; server waits 8 against 13 a MiB, ACKs 8 against 13.
- 64 KiB windows: 750 against 723 (medians 745, 716), wall 1,471 against 1,346, server waits 8 against 14.
- 256 slots (two calls a flush) against 128: 774 against 802; 128 kept.
- Reductions on the loopback 9 to 14 against 6 to 8 (receive-buffer drops of the larger bursts), no lost bytes.

## Proof

- Against an untraced HEAD build, five rounds at 1 MiB: 791 against 700 (medians 746, 697), server waits 8 against
  13. Lossless 1 Gbit/s with 10 ms each way (three rounds, 8 and 64 MiB): 101 against 101 (medians 99, 88), wall 104
  against 103. Memory per held connection 53.2 against 53.5 KiB (2,000 at each end, two rounds).
- Debug crd-net-tests 1,283 of 1,291 (8 skip, 40.5M assertions); the 19 CTest guards pass.
- win-debug `[io-loop],[quic-client],[quic-server]` 61 cases pass; win-clang-cl builds crd-net-tests; LLVM 22 tidy
  clean on io_loop.cpp, test_io_loop.cpp and congestion.cpp.

## Next

1. CI: the first finished run holding 6706bc9c through this batch (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC
   build); win-debug-scalar's DX12 curve case in the next run whose tier holds that lane.
2. The bulk gap's other structural lever, the client's system time (0.25 against msquic's 0.14 s a GiB), measured
   at 128 slots; the server's remaining 8 waits a MiB against 3.4.
3. Rotation: the startup-loss trade-off (the 750 us and 500 us polled hosts' first slow start at or under the 50 us
   host's drops), then the slow-start hold's two preconditions, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
5. Line cuts (named in the row) return only when a profile shows one body above 3% of the client's samples.
