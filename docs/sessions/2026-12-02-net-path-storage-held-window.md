# 2026-12-02: NET-PATH, a window the sent-packet storage holds back no longer grows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [the window skeleton](../design/network-foundation.md).
All runs on this PC (WSL2 linux-gcc-debug and linux-clang-fuzz, LLVM-22 tidy against win-debug); no cloud machine.
**CI first:** nothing to fix. 46824516077 (b9108935) is still running with no failed job; 46841336699 (259532f4) was
cancelled and 46842164841 (34fdb082) is pending. The batch-12 follow-up holds: LLVM-22 tidy is clean on
`test_bbr.cpp` and `bottleneck_fixture.hpp`. BBR is set aside this batch (one batch in three, operator rule).

## Landed

- `CongestionController::on_limited` takes a `CongestionHold` (Window, Pacer, Storage) instead of a bool.
  `QuicConnection::gate_data` reports Storage when the window has room and data waits on the sent-packet storage or
  the frame ledger (`storage_holds`). It does this both where the pacer would have released and where it holds.
- The window controllers (NewReno, CUBIC, Prague) do not grow in a round the storage held, nor in the round after
  (RFC 9002 section 7.8). The pacer's holds in the same rounds no longer count. The burst and `state().limited` are
  unchanged. This applies at every policy version, with no new version gate: every version states the 7.8 rule. BBR
  and the rate controllers ignore Storage, so BBR's path, including its 128-packet bound, is unchanged.
- `bottleneck_fixture.hpp` reports Storage when its own record of the flight is full. The fuzz target has a storage
  hold op, and its oracle now covers it: a window that only the storage held never passes its initial window.

## Evidence

- New case `QUIC congestion: a sent-packet storage that holds the flight back keeps the window from growing`
  (1 Gbit/s, 2 ms, 32 MiB, on exact timers and 1 ms turns). Its rows: NewReno and CUBIC at 128 packets, plus CUBIC
  with the ledger binding (1,024 packets, 128 frames) and with both binding (128 and 128). On HEAD it failed with the
  window at 510,304 bytes on exact timers and 31,039,578 at 1 ms turns, over a peak flight of at most 204 KB. Now the
  window at the end equals the window halfway in all eight runs, and it is at most 408 KB on exact timers. The 1 ms
  turns still end at 2.09 MB. That growth comes from the pacer's holds in slow start, before the storage first fills
  (flights of 53 to 118 KB). It belongs to the surviving Remaining item that holds the slow-start window to the
  flight its burst leaves.
- Teeth on the connection: with the ledger branch removed, the ledger and both rows fail (31 MB, 510 KB). With the
  packet storage's early `return has_data()`, which counts no stream frame while the ledger is full, the both-full
  row fails (20.5 MB, 510 KB). The fix falls through to the ledger check instead.
- New controller case: a Storage hold vetoes the Pacer and Window holds of its round and of the next. Growth resumes
  after that, and BBR's `limited` ignores Storage. Teeth: without the veto, both cases fail (4 checks × 3
  algorithms, and 2 × 2 connection checks).
- crd-net-tests (linux-gcc-debug): 342 `[net-path]` cases pass (8 skip) and the other 889 pass. A scratch counter
  (since removed) shows which cases report a Storage hold in `[net-path]`: the new cases, the 128-packet storage
  case, the full-storage path case, and the dark-path multipath case (5 holds; its checks hold). It also fires in
  the fixture (221 holds): the release-quantum case's 2.5 MB-queue flow fills the fixture's 8,192 records, and its
  checks hold. The simulator grid's rows (queues of 512 KiB at most) stay under 8,192 records; that is reasoned, not rerun.
  The netem board at `--sent-packets 128`, the source of the 266 MB figure, was not rerun.
- LLVM-22 tidy is clean on every changed file: the win-debug database, plus linux-gcc-debug for the fixture and the
  fuzz target.
- crd-fuzz-net-congestion: the 14 corpus inputs replay clean. libFuzzer ran 814,863 executions (seed 20261202) into
  a scratch directory, all clean.

## Next

1. The stream receive window tuned to the path (41 against msquic's 327 MiB/s on a 20 ms path).
2. The next BBR batch: drive the two-way fixture from a failing row's recorded upload (2026-12-02 two-way note).
