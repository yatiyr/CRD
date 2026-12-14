# 2026-12-14: NET-REACH, the path a client left answers the server's check, and the ChannelBind retry's mutants

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S83 decision 6](../design/network-foundation.md#ice-host),
[S89 decision 6](../design/network-foundation.md#ice-relay), the client's own moves (RFC 9000 sections 8.2.2, 9.3.3).

## CI

49181019986 (9a2b7e52f, the macOS proof run) is still queued; its finished reds, win-vs and the Windows repository
checks, are the register's Sudan entry only (S/RES/2841 still unpublished). 49192866498 (8d7380fc8) is pending.

## S83 decision 6's regression case: the stated cause did not hold

- First run (relay leg held past the direct validation, client retiring at validation): no refusal in all 20 runs.
  Counters showed why. At both moves the client's QUIC dropped every datagram of the server's section 9.3.3 check
  of the path it left (6 to 7 `foreign_datagrams` per move), and the server's check failed by timeout each time.
  The client forgot the path it left as soon as the server followed (`leave_fallback`), with a PATH_RESPONSE still
  owed there, against section 8.2.2's MUST. So the answer a97505578 meant to protect was never sent, and macOS's
  one refusal on 2f0b20e15 is **not explained by it. Its cause is still unproven.** Its log in 49181019986 is the
  next read.
- Fix: a client keeps the path it left one validation timeout after the server followed (`Tuples::left_until_ns`,
  on the path timer). There it answers the server's check, then forgets the path and retires its ID. Another move
  forgets the path at once.
- The regression case is now deterministic. Holding the relay leg from the generation's start to the direct
  validation, retiring at validation refuses the answer and fails the server's check. Retiring by the rule answers
  it, with both server checks validated. 15 of 15 runs pass. HEAD's connection fails both arms.

## S89 decision 6: the ChannelBind retry's mutants

Four of the five mutants fail cases in test_ice.cpp:
- `channel_wait` with 403 and 420 as a minute fails 2426 and 2437.
- `selecting()` without its epoch term fails 2531.
- The refused early-out removed fails nine checks between 2378 and 2465.
- `bind()` not rearming fails 2504 and 2505.

`selecting()` without its joined term survived because it is equivalent: `complete()` requires a joined user, and
`leave()` resets the user. That term is now removed and the invariant is commented.

## Evidence (linux-gcc-debug; release for the board)

- The full `crd-net-tests` run passed except two migration checks, which assumed the path is forgotten at once. They
  now wait a validation timeout and assert the server's check ended unfailed. `[ice-relay],[turn],[relayed-quic],`
  `[ice-host],[client-migration],[preferred-address]` pass, except the two netns cases that need root.
- Loopback board, MiB per CPU-second at both ends, best of five interleaved rounds, `--guarded 64 --baseline-guarded`
  `--relay-paths`, two runs with the programs swapped. Cells are HEAD / 8d7380fc8. `deliver` stays inlined.

| row | run 1 | run 2 (swapped) |
|---|---|---|
| 1 MiB, plain | 880 / 867 | 877 / 875 |
| 1 MiB, guarded | 863 / 853 | 873 / 864 |
| fixed 64 KiB, plain | 526 / 526 | 525 / 523 |
| fixed 64 KiB, guarded | 520 / 516 | 511 / 509 |

- Fuzz (linux-clang-fuzz): the quic-connection, ice-host and ice-relay corpora replay clean; libFuzzer on
  `crd-fuzz-net-quic-connection` for 600 s (seed 483) ran 25,803 inputs and found nothing.

## Next

Read 49181019986's macOS log for the refusal's real cause. Then the relayed rows on the loopback board (a TURN server
in the board's arm, a channel bound, `rebind()` per relayed datagram), then the TSan SEGV in
`crd-hesap-tensor-permute-kernels-at-sse2` (job 151200083632) on linux-clang-tsan, recorded on SIMD-PERF.
