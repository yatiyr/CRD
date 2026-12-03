# 2026-12-04: NET-PATH, two single-seed bounds held over every entropy seed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the follow-up the [grease pool](2026-12-03-net-path-grease-pool.md)
named: whether the PMTU fall toward one end (110 ms) and Prague's L4S step queue (4,000 bytes) hold on HEAD over the
fixture's other seeds. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT
ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release and -debug; LLVM 22 tidy against win-debug); no cloud machine.
**CI first:** nothing to fix: 47176114382 (96cd2090) has no failed job, 16 jobs still running; 47192064990 cancelled.

## Found: HEAD failed both on seeds the cases never ran

- The fixture has four entropy seeds (`kSeeds[seed % 4]`). Over seeds 0 to 39 on HEAD: the fall toward one end was
  found in 97.4 ms (seeds 0, 1) or 110.3 ms (seeds 2, 3); Prague's queue was 4,512, 3,519, 3,416 and 3,543 bytes
  (seeds 0 to 3; the case ran 3). The mid-transfer fall is 101.1 ms on every seed.
- Fall, traced: both trajectories match until the server's first flight after the fall ends. Seed 0's ends in a
  123-byte packet the path carries, whose acknowledgement starts the first suspicion at 57.4 ms; seed 2's ends in a
  1,459-byte one, so the suspicion waits for the next flight's small tail (70.3 ms). Each canary's acknowledgement
  then finds the black hole exactly 40.0 ms later. Not a defect: the first suspicion needs some acknowledgement.
- Queue, traced: datagrams arrive two together within 0.2 ms, the first just under the step. Seed 0's 4,512 bytes
  were found by a 46-byte acknowledgement 232 us behind a full datagram; seed 3's pairs (the other one traced) reach
  the same occupancy (3,543 + 1,472 bytes) with no small datagram behind them to sample it.

## Landed (test only)

- The fall toward one end runs all four seeds: found within three round trips (`kOneEndFallFoundNs`, 120 ms), and a
  new `FirstFloor` filter requires the server's first canary and the black hole within 41 ms of it.
- Prague's step case runs all four seeds against one CUBIC run: queue at most the step plus three datagrams (two
  arriving together and less than one of additive increase), with every other check unchanged per seed.
- Teeth: with canaries off, the fall is found in 120.4, 98.2, 122.0 and 123.4 ms (seeds 0 to 3; seed 1 passes the 120 ms
  bound) and no canary ever leaves, which fails all four seeds (the canary check run as a CHECK). With CE ignored,
  Prague's queue is 151,712 bytes and it overflows. A reduction of alpha / 4 instead of alpha / 2 keeps the found queue
  at 3,956 to 4,512 bytes (HEAD's own range) and its mean at 1,158 to 1,240 against HEAD's 965 to 1,067: no queue bound
  separates it, and test_prague.cpp's "CE takes alpha / 2" case pins the reduction: that fault fails 13 of its 139
  assertions.
- Debug and release: `[quic-pmtu],[prague]` 48 cases pass after every tooth was restored and rebuilt; win-clang-cl
  builds crd-net-tests with no warning (79cdd7b2 included) and passes `[quic-pmtu],[prague],[quic-connection]`
  (252 cases); LLVM 22 tidy clean on both files.

Both bounds are looser than the single-seed numbers: the fall 120 ms against 110 (the 41 ms canary check carries
the teeth), the queue 6,416 bytes against 4,000. The alpha / 4 fault reaches 4,512 bytes on seed 3, which the old
bound caught there and the new one does not; HEAD's own seed 0 reaches the same 4,512.

## Next

1. The bulk gap against msquic: the client's next per-packet cost (write_packet's own 7.0%, write_streams 4.4%).
