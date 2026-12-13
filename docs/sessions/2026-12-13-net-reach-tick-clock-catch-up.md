# 2026-12-13: NET-REACH, TickClock's catch-up rate ends with its period, and QMux's close over WebSocket

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach); design: [DIAG.11b's TickClock](../design/runtime-diagnostics.md).

**CI first.** All 29 failed jobs of complete run 49041920488 (97c78b8f3) are read; win-shipping still runs. Every red
is the register's (Sudan: S/RES/2841 is still not in the UN document system, ODS returns HTML for it and a PDF for
2840), registered TP-5, or already fixed (turn.cpp's LTO null check, d956777c0; macOS's IPv6 DF case), except one:
linux-gcc-public-checks' `crd-net-qmux-interop-crate`, "cerid client ... 4x262144 server closes 42 over ws". The Cerid
client read 1036258 of 1048576 echoed bytes, then the crate's CONNECTION_CLOSE and a TCP reset (`socket_error=11`).

## What landed

- `TickClock` (crd-time): a re-anchor that finds the map ahead lowers the next period's rate so MonotonicClock
  catches up by that period's end. The lowered rate used to run until the next read, however late: a 0.5 us lead and
  a second with no read left the map 62 us behind, and the re-anchor stepped it forward by that much, so a wait timed
  on TickClock across the step (the ring wait, `wait_native`'s loop) ended early. Now the reader that finds the period
  over re-anchors and maps the time past the period at the slope measured since the calibration; a reader that loses
  the re-anchor reads the new map. The `test_force_map` seam takes a period.
- A UDP socket's wait across that re-anchor (`test_udp.cpp`): a forced lowered-rate map and 100 ms with no read,
  then a 300 us wait, held to the fine-wait case's 250 us floor on steady_clock. On the old rule the ring wait ended
  after 10 us (its first read re-anchors, its second reads the stepped map), so a step of this kind is a cause of the
  fine-wait case's early ends.
- The fine-wait case (`test_udp.cpp`) prints the host timer's shortest wait and both waits' spans on steady_clock and
  on TickClock before its checks, so an early end names its clock.
- QMux over WebSocket: a case where a stream's records and CONNECTION_CLOSE arrive in one flight; the server's
  application reads every byte (the ws Recorder now reads past the close). The crate interop's two server-close cases
  over WebSocket hold a second, by the rule the uni, reset and stop cases follow (a closing end whose last act is a
  write); the byte oracle is unchanged.

## Evidence

- Teeth: the new `[tick]` case with the old past-period mapping fails by 49,543,877 ns (the re-anchoring read that
  far below its MonotonicClock bracket; the next read stepped forward); with the fix `[tick]` passes three times on
  linux-gcc-debug and on win-debug, and all of crd-time-tests passes (75 cases).
- linux-gcc-debug: `[websocket],[qmux-host]` 73 cases pass; the fine-wait case 20 of 20 alone; full `[net]` (1,264
  cases): all pass, the fine-wait case among them, but the five that need a network namespace, as in the last batch.
- The wait case: 10 of 10 on linux-gcc-debug, 3 of 3 on win-debug; `[udp]` 21 of 22 runs clean on linux-gcc-debug,
  the first after the rebuild failed one case whose output was not kept; win-debug `[websocket],[udp]` 71 pass, 10
  skip. The `crd-check*`/`crd-no-*` guards pass but `crd-check-registers` (Sudan, above). crd-perf-tests pass. The
  mapped read's fast path is unchanged: only the once-a-period branch moved, so no board was run.
- LLVM 22 tidy clean on clocks.cpp, test_clocks.cpp, test_udp.cpp and test_websocket.cpp; Allman check passes.

## Next

CI: run 49060150984 (dbbfec500) and the run for this push; the rest of 49041909402; hosted proof of f3056e59d on
linux-gcc-asan. The fine-wait case closes when full runs show no early end; keep every `[udp]` run's log to name the
case behind the one unkept failure. The QMux hold is unrun locally (the crate peer is built only on public-checks):
audit the next hosted run, and register the crate's close once a no-hold run shows the bytes never reached Cerid.
The register: S/RES/2841 once listed. Then relayed candidates from `TurnClient` into ICE (board before it lands),
the lite implementation, the settle seam, the loop's watch handle on the board, and the rest of NET-REACH's Remaining
in order.
