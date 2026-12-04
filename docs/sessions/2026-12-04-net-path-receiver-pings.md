# 2026-12-04: NET-PATH, a bulk receiver's PINGs held its credit back

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the datagram-loss note](2026-12-04-net-path-datagram-loss.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this
PC (WSL2 linux-gcc-debug, linux-gcc-release, linux-clang-fuzz; `unshare -Urn` namespaces); no cloud machine.
**CI:** nothing to fix. No run containing a431b572 or later has finished (47265327955 pending, 47262679732 queued).

## Cause (temporary counters, removed)

On the lossless split link (1 Gbit/s, 10 ms each way), the receiver owed a MAX_DATA for up to 130 ms and could not send
it: its PING on every 16th ACK-only packet (36,000 ACKs a second) kept 15 KB in flight behind a 100 ms queue, past its
14.7 KB window, so only ACK-only packets left. The sender stalled on credit and the link idled. A 256 MiB connection
window did not help (69 MiB/s); the stream credit stalled the same way.

## Landed

- 37dfde96: an ACK-only run's PING goes once a round trip and only where the window has room (RFC 9000 section
  13.2.4, RFC 9002 section 7); ACK-only entries a new packet may take no longer grow the sent-packet storage. Tests:
  29 PINGs in 100 ms on the old rule against at most 6 now; a receiver's never-acknowledged PINGs stop at its window
  (14,744 against 14,720 without the room check). "PING once outstanding or once a round trip" was tried and dropped:
  the LEO learned schedule's phase offset left its 15 ms bound on seeds 0 and 1.
- The window watch held every client datagram to the window. With the fix, one ACK-only datagram (49 bytes, its
  record not in flight) left while BBR's loss cut held the window 2.2 KB under the flight; HEAD never sent one then
  (six buffers from 50% to 100% of the BDP). It now finds each packet's record by its tag and holds only in-flight
  packets to the window; letting data take half a datagram past the window fails two of its three cases.
- The PMTU case reached the server's probe by seed (2 of 4 on HEAD, 0 after the fix); the server now PINGs 5 ms after
  the fall on the even seeds, and the case checks the probe follows exactly then (found 179 ms after the PING).
- 21751de2: both boards report `work_ns`, the client's start to its last connection's work done; the driver's wall
  is that. The closing period (three PTOs) grew with the queue the transfer left: 167 ms at 8 MiB, 283 to 337 at 64.
- 5be38e25: `quic_board.py --help` crashed on the `%` in `--netem`'s example; doubled, with a test.

## Evidence

- Full `QUIC*` set, linux-gcc-debug: 475 cases, all pass but the router case outside a namespace, which passes under
  `unshare -Urn`. `crd-fuzz-net-quic-connection`: corpus replay clean, 12,628 libFuzzer runs in 300 s clean.
- Lossless row, 8 and 64 MiB, 5 interleaved rounds, wall as work time: crd-net 103, the previous engine 93, msquic
  112 MiB/s; 106, 101 and 122 MiB per CPU-second (median 104, 100, 108). By process exit the old engine read 70.
- 0.1% loss at 1 and 8 MiB: crd-net 107, msquic 45 MiB/s wall (short transfers, a noisy slope). Plain loopback:
  crd-net 1,237 against 1,563 MiB/s wall, 689 against 836 MiB per CPU-second (closing periods equal at both sizes).

## Next

1. The lossless gap left (103 against 112): 772 against 737 datagrams a MiB, then the standing queue (31.5 ms
   smoothed RTT at close): HyStart's conservative phase resumes slow start when a credit stall drains the queue.
2. The receiver's window cut 1 to 3 times on the lossless link: compare one end's datagrams sent with the other's
   received. A credit-limited sender's window still grows (a fixed 4 MiB window closed at 58 MB; RFC 9002 7.8).
3. The dry reading: rise-only kept off a 1 ms host whose window fits (why it drops 60), then version 10 and the drain;
   the drain trace (one equal-drop 60 Hz row's cap against HEAD's).
4. CI: the LEO learned-case times in the first finished run containing 1445af13; the first finished runs containing
   550cdf96, a431b572 and 37dfde96.
