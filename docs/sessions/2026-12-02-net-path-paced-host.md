# 2026-12-02: NET-PATH, a paced host on real kernel sockets and the sent-packet storage default

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: the growing tables in
[network-foundation](../design/network-foundation.md). All runs on this PC (WSL2, win-debug). **CI first:** nothing to
fix; no run containing 856a42f3 has finished (46737169363's one failure is the cut Vulkan download e58dbfbd retries).

## Found and landed

Over a netem loopback (`unshare -Urn`, 20 ms round trip) the board moved 7 to 8 MiB/s at 100 Mbit/s, 8 at 1 Gbit/s and
9 unlimited, where msquic moved 11, 112 and 327, with CUBIC's window at 34 MB. The cap was `sent_packets`' default of
128: 128 datagrams of about 1,426 bytes a round trip is 8.7 MiB/s at 20 ms.
- 0e6ed6f4: `sent_packets` defaults to `kQuicMaxSentPackets` (65,536) and `sent_frames` to eight records a packet
  (`kQuicMaxSentFrames`, 524,288, also the ledger's new maximum). The tables already grow and shrink with the flight.
  A new case (50 Mbit/s, 50 ms): the default peaks at 820 KB in flight with 96.2% of the link, 128 packets at 188 KB
  and 57.4%; with the old defaults its peak and rate checks fail. The growth case and multipath fixture keep 128.
- c5f34a3c: `quic_board.py --netem SPEC` (its own namespace) and `--sent-packets N`; the bulk table shows the sender's
  host turn and train cap.

## Evidence

- crd-net-tests: linux-gcc-debug 1,218 cases and win-debug 1,215 pass; `crd-net-quic-board-check` passes (release).
- 1 Gbit/s, 20 ms, 3 rounds: crd-net 99 MiB/s (8 at 128 packets), msquic 112; msquic 2.13 times the MiB per CPU-second.
- 1 Gbit/s, 150 ms, 0.01% loss, 128 MiB, one run each unless named: wall rate 1.1 MiB/s at 128 packets, 8 at 1,024
  (4 runs), 22 to 28 at 8,192 (2), 4.9 to 24 at the default (4). MiB per CPU-second: 86, 78 to 119, 75 to 91, 41 to
  95. `ack_frame` is 30% of the client's CPU at the default, 11.7% at 1,024: its ACK walk grows with stored entries.
  One stream's 16 MiB buffer (`kQuicMaxStreamBuffer`) held these flights to about 11,700 packets.
- At 0.1% loss and 20 ms, crd-net moved 7.3 MiB/s against msquic's 91. netem drops a whole segmented train on the
  loopback, so this is not yet a like-for-like comparison.

## Finer waits, before and after (a86eb8e1 with this board against this tree, 8,192 packets, 5 rounds)

The rates are equal (11 MiB/s at 100 Mbit/s and 20 ms, 111 to 113 at 1 Gbit/s and 2 ms), but the CPU is not. At
100 Mbit/s the finer waits send 1.9 datagrams a message against 7.0 and move 78 against 134 MiB per CPU-second
(measured turn 9.5 us against 192). At 1 Gbit/s they move 274 against 351. The pacer releases once its debt is paid,
so a host that wakes finely sends trains of one or two datagrams: a regression of 856a42f3.

## Next

0. Not yet pushed: with the storage no longer capping its flight (about 182 KB before), Cerid's BBR fails 3 of 180
   `crd-net-quic-interop-ngtcp2` rows over 2.5 MB/s, 30 ms and a 150 KB buffer, in both of two runs: 1.0 to 2.1% tail
   drops in Startup against the 1% allowed, and a 31.3 to 33.8 ms mean queue against 30. Its bandwidth sample reads up
   to 3.02 MB/s through the Python relay. Control (`--only "cerid bbr"`, 20 rows): 20 of 20 pass twice at 128
   packets, 19 and 18 of 20 at the new default. Fix BBR's overshoot (no threshold change), then push.
   (`crd-quic-board` builds only on linux-gcc-public-checks, so MSVC never compiles it.)
1. The pacer's release held to a send quantum: back to 134 and 351 MiB per CPU-second at equal rates.
2. The ACK walk over new ranges only: the default at or above 1,024's CPU a MiB on the 150 ms lossy row.
3. Storage-held window growth (RFC 9002 section 7.8), the stream window tuned to the path, single-datagram loss.
