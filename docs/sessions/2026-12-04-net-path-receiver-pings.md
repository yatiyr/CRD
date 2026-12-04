# 2026-12-04: NET-PATH, a bulk receiver's PINGs held its credit back

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the datagram-loss note](2026-12-04-net-path-datagram-loss.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this
PC (WSL2 linux-gcc-debug, -release, linux-clang-fuzz; `unshare -Urn`). **CI:** nothing to fix; scheduled run
47262679732's linux-gcc-asan shard 1 failed in "Install system dependencies" (the runner's packages, not the tree).

**Cause** (temporary counters, removed): on the lossless split link (1 Gbit/s, 10 ms each way) the receiver owed a
MAX_DATA for up to 130 ms and could not send it: its PING on every 16th ACK-only packet (36,000 ACKs a second) kept
15 KB in flight behind a 100 ms queue, past its 14.7 KB window. The sender stalled on credit and the link idled.

## Landed

- 37dfde96: an ACK-only run's PING goes once a round trip, only where the window has room (RFC 9000 section 13.2.4,
  RFC 9002 section 7); ACK-only entries a new packet may take no longer grow the sent-packet storage. Tests: 29 PINGs
  in 100 ms on the old rule against at most 6; never-acknowledged PINGs stop at the window (14,744 against 14,720
  without the check). "One outstanding or one a round trip" broke the LEO learned case's 15 ms phase bound; dropped.
- Oracle change 1: the window watch held every client datagram to the window; it now holds only packets in flight,
  found by tag in the client's records. Its one trip after the fix was a 49-byte ACK-only datagram under BBR's loss
  cut; data let half a datagram past the window fails two of its three cases.
- Oracle change 2: the PMTU case reached the server's probe by seed (2 of 4, then 0); the server now PINGs 5 ms
  after the fall on even seeds and the probe bound runs from that PING: found at 184 ms from the fall (179 from the
  PING, bound 180) on all four seeds when all ping.
- 21751de2: both boards report `work_ns` (start to the last connection's work done), the driver's wall. The closing
  period (three PTOs) grew with the queue a transfer left: 167 ms at 8 MiB, 283 to 337 at 64. 5be38e25: `--help`.

## Evidence

- All 1,277 crd-net-tests cases pass (the router case under `unshare -Urn`), and the 19 `crd-check`/`crd-no-` guards;
  the connection fuzz target replays its corpus and ran 12,628 libFuzzer inputs in 300 s, clean.
- Lossless, 8 and 64 MiB, 5 interleaved rounds: 70 MiB/s by process exit before; by work time the previous engine
  93, crd-net 103, msquic 112 (CPU median 100, 104, 108 MiB per CPU-second).
- 0.1% loss, 8 and 64 MiB, 7 rounds: median 3.3 against the previous engine's 2.7 MiB/s, CPU 68 against 70.
  Loopback, 3 rounds: 1,277 against 1,199 MiB/s at 1 MiB windows, 1,193 against 1,205 at 64 KiB (msquic 1,529
  and 1,560); CPU equal.

## Next

1. Interop rows against the real peers with this engine change (not run this batch).
2. The lossless gap (103 against 112): 772 against 737 datagrams a MiB, then the standing queue (31.5 ms at close),
   as HyStart's conservative phase resumes slow start when a credit stall drains the queue.
3. The receiver's window cut 1 to 3 times on that lossless link (datagrams sent against received); a credit-limited
   sender's window still grows (a fixed 4 MiB window closed at 58 MB; RFC 9002 7.8).
4. Carried: the dry reading (rise-only off a 1 ms host whose window fits), version 10 and the drain trace; CI: the
   LEO learned-case times in the first run containing 1445af13, and runs containing 550cdf96, a431b572, 37dfde96.
