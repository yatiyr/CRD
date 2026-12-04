# 2026-12-04: NET-PATH, the bulk gap's server half is a wake per train

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost", the
last batch's follow-up (the ACK rate and the idle rule). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release, -relwithdebinfo); no
cloud machine. **CI first:** nothing to fix: 47228154795 (389d2147) has 14 jobs passed, 19 running, none failed (its
win-asan shards started 00:49 UTC; the fine-wait figure stays unread); 47243039007 (4739b6a9) is pending.

## Measured (`quic_board.py --workload bytes`, 1 MiB windows; temporary switches, not committed)

- HEAD, 3 rounds: both ends 683 MiB per CPU-second against msquic's 835; server 1,606 against 1,855, client 1,188
  against 1,518. Server waits 16 a MiB (one a train, 19 us each); the client never waits. ACK datagrams 16 against 9.
- ACKs at msquic's rate (the asking arm with a 64-packet cap, 8 a MiB): 686 against 684 for the plain arm; server
  1,669 against 1,623, client 1,165 against 1,181, server waits still 16 a MiB. The idle rule (section 6.1) off as
  well: 8 a MiB either way, 680 against 687. Neither lever moves CPU; the idle rule needs no change.
- A first run of these arms read `getenv` per call inside `quic_ack_request` (4% of the client's samples under
  perf) and showed the asking arm 10% slower; the switches were cached and the arms rerun. Those numbers are void.
- Two trains a turn on a host finer than the quantum (`turn_most` doubled): messages of 29.2 datagrams, server waits
  15 a MiB, 684 against 696: the turn's credit cuts the second train, as `turn_most`'s comment records.
- A server whose loop never sleeps (an arm that skips the wait): client 1,164 to 1,341 and 1,209 to 1,344 MiB per
  CPU-second (3 and 5 rounds), wall 1,200 to 1,384 and 1,248 to 1,382 MiB/s, server 1,619 to 1,333 and 1,657 to
  1,343, both ends 677 to 669 and 699 to 672. The client pays for waking the sleeping server once a train (on the
  loopback the wake-up runs in the sender's `sendmmsg`): about 0.11 s of client CPU a GiB, the size of its 0.10 s system gap against msquic.
- Client polls per GiB equal its send messages (17,847 against 17,859): it never spins.

## Conclusion and next

- The ACK rate and the idle rule are closed as causes; the row's item now names the server's wake per train.
- msquic's server wakes 3.4 times a MiB because its unpaced client (no pacing below a 1 ms RTT) delivers several
  trains a wake. A spin costs the server what the client saves (both ends 672 against 699), so the next step is a
  way to fewer wakes a MiB that does not spin: the sender's trains grouped per wake, held to RFC 9002 section 7.7.
