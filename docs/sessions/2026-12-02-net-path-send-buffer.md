# 2026-12-02: NET-PATH, a send buffer that follows the path

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [stream set](../design/network-foundation.md#quic-stream-set).
All runs on this PC (WSL2 linux-gcc-debug, -release, -public-checks and linux-clang-fuzz; LLVM 22 tidy gate on
win-debug, linux-gcc-debug and -release); no cloud machine. **CI first:** nothing to fix: 46824516077 (b9108935) has
no failed job, 46860208420 is pending.

## Landed

- `QuicStreamLimits::send_max_bytes` (0 keeps a fixed buffer): a slot's send limit doubles from `send_bytes` at the
  writer's next `write()` or `send_room()` after its buffer held the stream (full, every byte sent, none lost or
  waiting on credit, the writer waiting; marked when the last byte leaves, with a writable event). Credit, congestion,
  a loss and QMux's `on_all_acked()` leave it; the slot keeps it until `trim()`; `send_limit()` reads it. Counted on
  HEAD first: the held instant fires 0 times on the loopback row and thousands of times a run on the 20 ms row.
- The board's crd-net arm tunes its stream window and send buffer up to the connection's 16 windows, as msquic's
  stream window does; a `--window` past `kQuicMaxStreamBuffer` (no limit accepts it) is refused.

## Evidence

- Cases: doubling to the maximum and a fixed buffer without one; `send_room()` widening; credit, one-packet
  congestion, a loss, QMux's acknowledgement and a refused growth; a slot's later streams and `trim()`; a QMux
  transfer; a connection over 50 ms (grows past the 312 KB the link holds, within 8 times) and 2 ms (one doubling at
  most, slow start's overshoot), both at 90% of the link. Teeth: each clause removed fails cases.
- crd-net-tests linux-gcc-debug: 1,776,202,470 assertions pass. LLVM 22 gate clean on every changed source.
- crd-fuzz-net-quic-stream-set: a limit changes only in its writer's call, one doubling, within its maximum, owed bytes
  and reported room within it; a new seed reaches a doubling (a quadrupling build fails on it). libFuzzer 1,024,734
  runs (seed 20261202, 420 s) clean.
- Board, interleaved with HEAD's build, MiB per CPU-second (wall MiB/s): loopback 1 MiB 628 (1,137) against 626
  (1,069), 64 KiB 623 (1,073) against 404 (650); netem 20 ms 923 (608) against 437 (27), msquic 442 (124) in the same
  two rounds (no ranking claimed: it read 164 to 401 before). Held memory 52.8 KiB both; handshakes 4,101 against
  4,040 per CPU-second; bursts' retake 1,603 against 1,618 us. `crd-net-quic-board-check` passes.

## Found: a live regression from 4560a8b3

- Fixed 1 MiB windows on the 20 ms row: 27 MiB/s wall at HEAD against 49 with that commit's blocked rule reverted
  (three interleaved rounds): the stale blocks it now ignores had been the updates that kept the peer's credit up.
- Tried: at its maximum, while updates come within two RTTs, an update each eighth read: 47 (a sixteenth 48), but it
  fails two cases. The 1 ms-turn case reduces 3 times where 0 (with a 4 MiB window HEAD reduces 2: its claim leaned on
  flow control, the turn-burst item on Remaining), and the multipath case spills 1 datagram where 16. Not landed.

## Next

1. The regression: the paced cadence landed with the turn case's claim made without flow control's help (the turn
   burst held to what the path drains) and the multipath spill case given a flood its credit does not hold.
2. BBR's turn (one batch in three), on the two-way fixture.
