# 2026-12-04: NET-PATH, a bulk packet's connection frames, CRYPTO and datagram asks gated by one answer each

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the turn case's cost](2026-12-04-net-path-turn-case-cost.md)
(the owed-frame mask). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT
ANY DEFERS!" WSL2 and win-debug, win-clang-cl here; no cloud machine. **CI:** nothing to fix: 47398217053 (96bac4c6)
has no failed job with 17 running; 47411283745 (c5365799) is pending.

## Change (exact by construction)

- `control_owed()` is the one answer to "does this packet owe a connection frame of its own" (HANDSHAKE_DONE,
  NEW_TOKEN, MAX_PATH_ID, PATH_STATUS, PATHS_BLOCKED, PATH_ABANDON, PATH_CIDS_BLOCKED, a retirement, an ID): `has_data`
  asks it after the stream frames, and `write_frames` runs its control block, unchanged, only when it says yes.
- The CRYPTO loop asks `pending()` (as `has_data` does) before probing the send buffer.
- `QuicDatagrams::has_frame` answers no at once with nothing queued (`next_for` would only clamp a cursor that its
  next call clamps first).

## Proof

- Differential oracle (not committed): the control block and the CRYPTO loop ran ungated and aborted on any byte or
  record written while the gate said no; `has_frame` aborted where the full walk disagreed. Full debug suite (1,282 of
  1,290, 8 skip, 40.5M assertions), the cids, connection and datagram corpus replays, and 300 s of libFuzzer on
  connection (10,278 runs) and datagram (113,192 runs), seed 41: clean.
- Teeth: `control_owed` without the PATH_STATUS term fails 8 cases, without the owed-ID term 60; the CRYPTO gate
  without lost bytes fails 41; `has_frame` needing two queued fails 36 (datagram, QMux, WebSocket, keyed).
- Callgrind, the board's 32 MiB bulk run, Ir outside jitterentropy's start-up: client 317.85M and 317.83M to 313.66M
  and 313.81M (**-1.3%**, about 180 a packet); server 218.67M and 218.51M to 218.46M and 217.87M (-0.2%).
- Board, five interleaved rounds against HEAD's relwithdebinfo binary: 1 MiB windows 711 against 688 MiB per
  CPU-second (medians 668 against 666: level), fixed 64 KiB 436 against 421 (medians 420 against 417).
- Committed source: debug crd-net-tests 1,282 of 1,290 (8 skip), the 19 guards on the fully built tree, win-debug
  `[quic-datagram],[endpoint]` (34 cases), win-clang-cl builds crd-net-tests, LLVM 22 tidy clean on both sources.

## What is left of the mask

`control_owed` itself costs 131 Ir a packet (the block was 164): four abandon and four status entries scanned by
stride, four ID spaces for retirements, two calls. The constant-time answer needs owed state kept as it changes (a
connection-wide retirement count beside each space's, owed bits for the status and abandon entries cleared at their
resets), each set site held by the same oracle and fuzzers.

## Next

1. CI: the first finished run holding 6706bc9c through this batch (MSVC, ARM64, clang-cl, the stream fuzzer's MSVC
   build); win-debug-scalar's DX12 curve case in the next run whose tier holds that lane.
2. The bulk gap: `control_owed` to constant time (above); `put_ack`'s other-slot loop (49 a packet), `data_allowed`
   (88), `put_owed_ping` (80), `write_path_frames` (57); `pending`'s walk in `write_streams`, `pace` twice a datagram
   and the 13 `data_path` calls; the copy into the send buffer. The boards stay level at medians, so the server's
   wakes (16 a MiB against msquic's 3.4) and the client's system time lead after these.
3. The slow-start hold's two preconditions, then the hold, the drain rule and the Prague sub-millisecond arm.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop.
