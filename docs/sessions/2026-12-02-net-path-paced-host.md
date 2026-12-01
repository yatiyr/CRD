# 2026-12-02: NET-PATH, a paced host on real kernel sockets and the sent-packet storage default

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [the growing tables](../design/network-foundation.md).
Everything ran on this PC (WSL2 linux-gcc-debug and -release, win-debug); no cloud machine. **CI first:** nothing to
fix. No run containing 856a42f3 has finished; 46737169363 still has 16 jobs running and only the cut Vulkan download
failed (e58dbfbd retries it).

## Found

The board over a netem loopback (`unshare -Urn`, 20 ms round trip) moved 7 to 8 MiB/s at 100 Mbit/s, 8 at 1 Gbit/s
and 9 with no rate limit, where msquic moved 11, 112 and 327. CUBIC's window was 34 MB, with no reduction. The cap was
`sent_packets`, 128 by default: 128 datagrams of about 1,426 bytes a round trip is 8.7 MiB/s on a 20 ms path.

## Landed

- 0e6ed6f4: `sent_packets` defaults to its maximum, `kQuicMaxSentPackets` (65,536), and `sent_frames` to eight
  records a packet, `kQuicMaxSentFrames` (524,288; the ledger's maximum rose from 65,536 to match). The tables
  already grow with the flight and shrink once idle, so the window and the peer's credit now bound a flight.
- New case: on a 50 Mbit/s, 50 ms path, the default reaches a peak flight of 820 KB and 96.2% of the link in the second
  half, and a 128-packet storage holds 188 KB and 57.4%. Teeth: with the old defaults the peak and rate checks fail.
  The configuration case refuses each ceiling plus one and an empty ledger. The growth case and the multipath fixture,
  whose paths no rate bounds, keep 128 packets by name.
- c5f34a3c: `quic_board.py --netem SPEC` runs the board in its own network namespace with that qdisc on the loopback,
  `--sent-packets N` sets crd-net's storage, and the bulk table shows the sender's measured host turn and train cap.

## Evidence

- crd-net-tests passes in full on linux-gcc-debug (1,218 cases) and win-debug (1,215); `crd-net-quic-board-check`
  passes on linux-gcc-release.
- Board at 1 Gbit/s and 10 ms each way (3 rounds), MiB per wall second: crd-net 99 (8 at 128 packets), msquic 112.
  msquic still moves 2.13 times as many MiB per CPU-second (363 against 170).
- At 1 Gbit/s, 20 ms and 0.1% loss, crd-net moved 7.3 MiB/s against msquic's 91. netem drops a whole segmented train on
  the loopback, so msquic's 33-datagram trains meet fewer loss events: this is not yet a like-for-like comparison.
  At 0.002% loss, crd-net's CPU a MiB held (155 to 173 against 166 with no loss), with about 5,600 packets in flight.

## Finer waits, before and after (a86eb8e1 with this board against this tree, 8,192 packets each, 5 rounds)

Both paths moved the same rate: 11 MiB/s at 100 Mbit/s and 20 ms, 111 to 113 at 1 Gbit/s and 2 ms. The finer waits
cost CPU, though. At 100 Mbit/s the sender sends 1.9 datagrams a message against 7.0, with 213 ACKs a MiB against 98,
and moves 78 against 134 MiB per CPU-second (1.70 times the CPU). Its measured turn is 9.5 us against 192 us. At 1 Gbit/s
it moves 274 against 351 (1.28 times). The pacer releases a packet as soon as its debt is paid, so a host that wakes
finely sends trains of one or two datagrams.

## Next

1. The pacer's release held to a send quantum (to what a turn of the old host carried), so the finer waits keep whole
   trains. The two boards above are the gate, with the simulator grid unchanged.
2. A storage that holds the flight back kept out of window growth (RFC 9002 section 7.8): at 128 packets the window
   reached 266 MB over a 180 KB flight, because the pacer's holds count as limited.
3. The stream receive window tuned to the path (1 MiB holds a 20 ms path to about 41 MiB/s), and the loss comparison
   on a link that drops single datagrams.
