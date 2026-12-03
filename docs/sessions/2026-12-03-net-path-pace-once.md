# 2026-12-03: NET-PATH, the pacing computed once a call and the full packet's call clearing nothing

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (the
sender's user time per packet). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release, -debug, linux-clang-fuzz); no cloud machine.
**CI first:** nothing to fix: 47013202456 (schedule) and 47025202916 (f49136e7) have no failed job, 47030002681 pending.

## The empty call's moved cases, found

- Each case run alone against HEAD's binary (assertion counts): skipping `next_frame` at the caller when no room is
  left moves 27 cases, not 3. Keeping the call but letting it only sweep (no candidate, no clear) moves none: the 4
  that differ (0-RTT before a Retry, a ticket's 0-RTT, the ticket cache, QMux's seeded stalls) vary between HEAD runs.
  The cause is the sweep: the call that finds a packet full unlists the streams that drained, so a stream written
  again goes to the end of its round. Skipped, a drained stream kept its place and went ahead of a waiting one.

## Landed

- `QuicStreamSet::next_frame` with no room only unlists drained streams; `frame` and `record` are left as they were.
- `CongestionController::pace(rtt)` returns the pacing rate, burst and release quantum in one call (the default
  composes the three); the window controllers divide by the RTT once for all three (`burst_at`, `quantum_at`), Prague
  keeps its own burst. `QuicPathControl::release_ns` and `on_sent` and the bottleneck fixture take it: five divisions
  a packet become two.
- Tests: every controller's `pace()` equals the three over 40 rounds with a loss at five RTTs (3,608 assertions); a
  stream drained by a full packet waits behind the stream that waited, and the no-room call writes nothing. The
  congestion fuzzer checks `pace()` against the three on every pacer step. Teeth: the window controllers' pace with
  the initial window as burst fails NewReno and CUBIC; Prague without its override fails Prague (195 lines); a
  no-room call that returns before the sweep fails the round case.
- Wire unchanged: the `[.grid]` output is identical to HEAD's but for line numbers and the seed; 1,251 of 1,263 cases
  match HEAD to the assertion, the rest the 4 HEAD-variable cases and 8 Windows skips.
- crd-net-tests debug 1,265 cases, 1,257 pass, 8 skips; the 19 `crd-check`/`crd-no-` guards pass; replays of both
  corpora clean; libFuzzer 180 s each, congestion 374,389 runs and stream set 549,823, no artifact; LLVM 22 tidy
  clean on the three changed sources.
- Board, interleaved with HEAD's binary (5 rounds): 1 MiB windows, client 1,071 against 1,027 MiB per CPU-second, both
  ends 627 against 621, wall 1,069 against 1,027 MiB/s (server 1,512 against 1,570); fixed 64 KiB, client 787 against
  742, both ends 445 against 428, wall 695 against 672. One run: the client's 4 to 6% and the server's move are within
  the spread the last slice saw.

## Incident

- A whole-suite `-s` run (every assertion printed) wrote 299 GB into WSL and filled C:; the file is deleted and the
  guest trimmed, but the non-sparse `ext4.vhdx` stays 782 GB until the user compacts it.

## Next

1. The ACK-rate lever: the cap past one receive train (picoquic's 64), measured on the board.
2. The client's next per-packet cost from a fresh profile at 1 MiB windows.
