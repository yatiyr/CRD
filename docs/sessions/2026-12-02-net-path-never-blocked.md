# 2026-12-02: NET-PATH, a fixed window fed between two connections without blocked frames

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [stream set](../design/network-foundation.md#quic-stream-set).
All runs on this PC (WSL2 linux-gcc-debug); no cloud machine. **CI first:** nothing to fix: 46882016687 (f324cb42)
has no failed job yet (19 running) and 46898600128 (48e3e1df) is pending.

## Landed

- `QuicStreamSet::send_credit(id)`: the peer's grant on a stream (MAX_STREAM_DATA), 0 for a stream not sending.
  With `connection_credit()` it lets a writer stay within credit, so no data waits on it and no blocked frame is
  owed (`QuicSendCredit::blocked_owed` needs waiting data). The stream set's credit case checks its first value, a
  stream not open and the raise a MAX_STREAM_DATA brings.
- New connection case (test_quic_congestion.cpp): two `QuicConnection`s over the Pair's 50 ms path, a 50 Mbit/s link,
  a 64 KiB window fixed on the stream, on the connection or on both, 4 MiB per run. The client writes only within
  the server's grants in one arm and past them in the other. The case checks that the arms differ in exactly that,
  that neither window tuned, and that credit, not the link, holds the rate. The oracle comes from the model, not the
  run: seven eighths in flight over 50 ms plus one eighth's 1.3 ms through the link (8 KiB at 50 Mbit/s) is 85.3%.

## Evidence

| Window fixed | never blocked | blocked frames | never blocked, step() = 2 | blocked, step() = 2 |
|---|---|---|---|---|
| stream | 90.5% | 97.3% | 50.6% | 90.7% |
| connection | 90.5% | 97.3% | 50.6% | 90.7% |
| both | 90.5% | 92.9% | 50.6% | 71.9% |

- Percentages are the window moved per 50 ms in the second half of each run. The check is at least 85%.
- With step() fixed at 2 (built, run, then restored and rebuilt), four arms fail: the three never-blocked arms and
  "both, blocked".
- crd-net-tests (linux-gcc-debug): 1,241 cases, 1,233 pass and 8 skip, 1,902,637,186 assertions; the crd-net
  CTests pass. MSVC win-debug builds crd-net-tests (with the last batch's `step()` and probe gate) and passes the
  new cases. linux-gcc-public-checks builds and passes them; the 19 `crd-check`/`crd-no-` guards pass. LLVM 22
  tidy is clean on the changed sources; clang-format changes none of the added lines.

## Next

1. A connection whose turn passes its round trip: 60 Hz over 100 Mbit/s and 2 ms moves 7% of the link (29 KB peak
   flight).
2. BBR's turn (one batch in three), on the two-way fixture.
