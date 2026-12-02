# 2026-12-02: NET-PATH, BBR's overshoot traced to the loaded return path, and live swaps fuzzed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows
[the BBR default bound](2026-12-02-net-path-bbr-default-bound.md).
All runs on this PC (WSL2 linux-gcc-public-checks, -debug and linux-clang-fuzz). Scratch traces stayed outside the tree.

## CI first

win-tidy (46754853982, on 472bae66) refused `kFineNs` and `kFloor`: function-local constants are lower_case.
415facd0 renames them in test_udp.cpp and in the Linux-only stream poller case, which the Windows tidy cannot see;
both files and the board (UNGATED on the Windows database) are clean under the Linux databases.

## BBR on the 2.5 MB/s relay rows, storage at 65,536 (10 rows a run)

- Reproduced: 7 to 10 of 10 pass in 11 base runs. 16 rows failed in all: Cerid-server rows dropped up to
  2.09%, and Cerid-client rows failed on the queue (up to 35.0 ms).
- The relay is not the cause: its sends leave on average 0.06 ms after their due time and at most 0.49 ms; none
  is 2 ms late.
- For the server rows the return path is the cause. With the server-bound direction unlimited (scratch relay copy),
  all 25 Cerid-server
  rows dropped nothing, with a 5 to 7 ms queue and 0.93 to 0.95 of the link on the lossless rows (base: 0.63 to
  0.89). The 128-packet bound passes 50 of 50 rows.
- Traced (a scratch round log): ACKs for the server's data wait behind the client's upload. When that queue drains,
  the RTT falls (69 to 36 ms in one round) and the compressed ACKs read 2.77 to 3.50 MB/s through the 2.5 MB/s link,
  while `extra_acked` reads 60 to 132 KB. The window then reaches 245 to 325 KB against the 225 KB the path holds.
  Every traced drop burst is in Startup (one run stayed there for 22 rounds on rising false readings). The failing
  Cerid-client row dropped nothing: its 2.76 MB/s reading appeared in Drain and held a 35 ms queue in ProbeBW
  Cruise. The unlimited control does not test that row (its own data then meets no link).
  The direct oracle: 4 to 7 of 10 connections a run read a bandwidth over 2.575 MB/s.
- One candidate, no gain: a rate sample's ACK interval lengthened by the RTT's fall since its delivery stamp left
  the oracle unchanged (5 to 8 of 10 connections over 2.575 MB/s, 8 failing rows in 5 runs; base 4 to 7, 16 in 11).
  How often the correction fired was not counted. It is not kept; the engine is unchanged and the bound stays.

## Live congestion swaps fuzzed (closes the last note's gap)

- crd-fuzz-net-quic-connection gains script op 0xF1: one end's `set_congestion()` from the next byte (six
  controllers, a refused interface version, pacing off). The oracles: the answer equals `congestion_policy_valid()`,
  a refusal leaves the controller, and the existing checks hold (allocation accounting, the stream carried whole).
  A script opening with 0xF1 runs both ends on defaulted sent-packet limits; the 76 earlier inputs keep 64 packets.
- Two seeds were added to the corpus (all 36 seeds are in it, four under libFuzzer's SHA-1 names). Seeds and
  corpus pass on linux-gcc-debug; libFuzzer ran 600 s (seed 1, scratch directory, 22,453 runs, no finding).
- Teeth: a swap that replaces no controller fails the seeds. Returning the lowered-ceiling gate to all stored
  entries (46c51aaa) does not fail them: the harness's 8 KiB windows never hold 128 packets. That stall stays
  covered by the unit test "QUIC BBR: a defaulted storage holds its flight to kQuicBbrSentPackets ...".

## Next

1. A different NET-PATH Remaining item with a local deterministic gate (the ACK walk over newly acknowledged ranges
   only). BBR returns first as a fixture whose return delay falls 35 ms in a round, failing on HEAD.
