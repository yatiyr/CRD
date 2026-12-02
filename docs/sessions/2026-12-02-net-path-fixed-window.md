# 2026-12-02: NET-PATH, a fixed window's rate back from 4560a8b3

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [stream set](../design/network-foundation.md#quic-stream-set).
All runs on this PC (WSL2 linux-gcc-debug, -release and linux-clang-fuzz); no cloud machine. **CI first:** nothing to
fix: 46824516077 (b9108935) ended green; 46860208420 (9aa9eaba) has no failed job so far, 46874504841 is pending.

## Cause and fix

- 4560a8b3 stopped answering a DATA_BLOCKED or STREAM_DATA_BLOCKED naming a limit under the latest, to keep it from
  doubling a tuning window. A window already at its maximum cannot double, and there those stale blocks were the
  updates that kept a credit-limited peer fed: without them only the half-window updates remain.
- `QuicReceiveWindow::on_peer_blocked`: at the window's maximum a stale block is owed an update when the read since
  would raise the limit; under the maximum it still owes and tunes nothing (the 64 KiB to 4 MiB case stays at 2 MiB).
  This corrects the 2026-12-02 sentence that a stale block owes no update.

## Evidence

- New gate: a 64 KiB fixed window over the Pair's 50 ms path must move at least 85% of the window per round trip.
  HEAD fails it at 51% (667,738 of 1,310,720 B/s); the fix reads 90.4%. The 1 ms-turn case (0 reductions), the
  multipath spill case and the tuning case pass unchanged.
- Restated oracles: the unit case (a stale block at the maximum is owed exactly the read since, and the window stays;
  under it, nothing), the stream-set case (both frame kinds at the maximum: MAX_STREAM_DATA 16684, MAX_DATA 24876)
  and crd-fuzz-net-quic-stream (owed after a stale block equals owed before, or the maximum with a raise).
- crd-net-tests linux-gcc-debug: 1,238 cases, 1,776,252,963 assertions pass. libFuzzer (seed 20261203, scratch
  directory): crd-fuzz-net-quic-stream 1,175,575 runs, -stream-set 564,453, clean. The committed corpus did not
  reach the new clause (it replays clean on HEAD's rule): seed `window-stale-at-maximum` (seed-ddad22a6cf933a6c)
  fails HEAD's rule on the oracle and passes the fix.
- linux-gcc-public-checks: the six interop CTests pass (QUIC against ngtcp2, picoquic and msquic, HTTP/3 against
  nghttp3 and quiche, `crd-net-quic-board-check`). LLVM 22 tidy (win-debug database) clean on the six changed engine
  and test sources; the board source is outside that database.
- Board, `--fixed-windows` (new: crd-net's windows stay at `--window`), 1 MiB, netem `delay 10ms`, 3 interleaved
  rounds each: 48 MiB/s wall against 27 at HEAD (27.7 against 41.3 datagrams a send message, 17 against 14 ACKs and
  15 against 4 client waits per MiB: HEAD stalls on credit and bursts); 49 against 49 for a build answering every
  block, with equal mechanics (32.4 against 33.1 datagrams a message, 19 ACKs and 18 client waits per MiB each), so
  its 445 against 460 MiB per CPU-second is the two-binary layout floor (460 against 473 against HEAD).
- Tuned loopback rows against HEAD: 1 MiB 618 against 627 MiB per CPU-second (1,049 against 1,028 wall); 64 KiB
  613 against 610 (1,010 against 1,088), repeated over 5 rounds 621 against 618 (1,119 against 1,029); mechanics
  equal per MiB. `--check` passes with and without `--fixed-windows`.

## Next

1. A peer that never sends blocked frames still gets the half-window cadence at a fixed maximum (never on main).
2. BBR's turn (one batch in three), on the two-way fixture.
