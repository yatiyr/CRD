# 2026-12-03: NET-PATH, a stream frame cleared once a call

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (the
sender's user time per packet). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-debug, -release, linux-clang-fuzz; win-debug and win-clang-cl);
no cloud machine. **CI first:** nothing to fix: 47001523154 has no failed job, 47025202916 (f49136e7) is pending.
Last batch's follow-up: win-debug (MSVC) and win-clang-cl build 8cccee45's crd-net-tests with no warning and pass
`[ack-frequency]` (10 cases); ARM64 stays CI's.

## Measured first (1 GiB, 1 MiB windows, perf task-clock with DWARF call graphs)

- The client's profile is flat: the AEAD 25%, memmove 5%, and crd-net's own code the rest, no function above 5% but
  `write_streams` at 8.9% self. Its hot instructions follow `rep stos` of 248 and 256 bytes: `QuicFrame{}` cleared
  about 8 times a packet (the declaration, `next_frame`'s entry and false, `control_frame`'s and `data_frame`'s entries,
  over the call that fills the packet and the call that finds no room). 143 of 2,311 samples, 6% of the client.

## Landed

- `QuicStreamSet::next_frame` clears the frame once a call; its producers no longer clear it per candidate. A candidate
  that does not fit leaves fields behind, and every producer sets each field its kind writes (QuicFrame's table).
- Samples behind a `rep stos` in `write_streams`: 143 to 21 of about 2,300.
- Wire unchanged: the 1,213-line `[.grid]` output is byte-identical to HEAD's; 1,259 of 1,262 release cases match HEAD
  to the assertion, and the 3 others vary on HEAD too (QMux's seeded stalls, 0-RTT before a Retry, and a ticket's
  0-RTT: 307,718 to 307,746 in three HEAD runs).
- Test: a RESET_STREAM_AT that does not fit in 12 bytes, then the resent STREAM frame at offset 0, compared byte for
  byte with a frame built on its own. Teeth: `data_frame` setting the offset only when it is not 0 fails 1 case.
- Board, interleaved with HEAD's binary (5 rounds): 1 MiB windows, client 1,032 against 1,001 MiB per CPU-second, both
  ends 631 against 604, wall 1,105 against 1,066 MiB/s; fixed 64 KiB windows, client 739 against 734, both ends 423
  against 424, wall 714 against 716. No regression, and no gain the rounds separate from noise (the server, which
  writes almost no stream frames, moved 6% in the same run): the sample count above is the evidence.
- crd-net-tests debug: 1,263 cases, 1,255 pass, 8 Windows skips; MSVC `[quic-stream-set]` 35 cases. Replays of eight
  corpora (stream set, the three QMux, quic-connection, HTTP/3, WebSocket tunnel, WebTransport) clean; libFuzzer
  stream set 545,130 runs and QMux 66,550 in 180 s each, no artifact. LLVM 22 tidy clean on both changed sources.

## Found, not taken

- Skipping `next_frame` when no room is left would save that call's two clears too (client 5% faster at both window
  sizes, one order each), but it moves 3 deterministic cases (a Packet Too Big report, a stateless reset, the largest
  datagrams), cause not yet identified: the empty call unlists drained streams and refreshes a ready reset's final
  size, and which of the two the cases read is not shown.

## Next

1. The cause of the empty call's 3 moved cases, then its two clears skipped without moving them; the pacing rate,
   burst and release quantum recomputed about five times a packet (a 64-bit division each, about 4%).
2. The ACK-rate lever: the cap past one receive train (picoquic's 64), measured on the board.
