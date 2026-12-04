# 2026-12-04: NET-PATH, the loss response on a link that drops single datagrams

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the dry-reading note](2026-12-04-net-path-dry-reading.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this
PC (WSL2 linux-gcc-release, `unshare -Urn` namespaces); no cloud machine.
**CI:** nothing to fix. Every push run after 47228154795 (389d2147) was cancelled before it ran, and 47258352465
(548dae68) is pending, so a431b572 still has no hosted run. 47228154795's win-public-checks job ended at 3 h 01 min
(under its 300-minute limit; the workflow cancels only pull-request runs in progress) with GitHub's
record holding only "The operation was canceled": closed as not determinable from it.

## Landed

- `quic_board.py --netem`: a tbf root (8 Gbit/s, a 1,984-byte bucket) splits each segmented train into its datagrams
  before its netem child, so netem's loss and limit act on datagrams. The spec must give netem's `limit`;
  `duplicate` and non-random loss models are refused. Each run's link is proven: crd-net's ends received every
  datagram in its own message (msquic's receive events may join several), netem took every datagram both ends sent,
  tbf dropped none itself, and netem's drops sit within 6 sigma of the random loss (a queue overflow fails). An
  msquic arm's split is proven through the crd-net arms on the same link.
- `test_quic_board.py` (CTest `crd-net-quic-board-link`, no build): 11 cases over the refusals, the qdisc commands and
  each failure of the check. Small wall rates print a decimal.
- crd-quic-board reports its sender's window, slow start threshold, reductions and smoothed RTT at close; the bulk
  waits table shows them.

## Evidence (1 Gbit/s, 10 ms each way, limit 100,000, 3 rounds, bytes 8 and 64 MiB unless named)

- Teeth: with a 64 KiB bucket the run fails ("the server received 751 datagrams in 620 messages"); the real bucket
  passes. netem's packet counter counts a train's datagrams, so the receive messages, not it, prove the split.
- 0.1% loss: crd-net at or above msquic in all five runs (two at 16 and 128 MiB, one at 1 and 8 MiB without a
  rate); the last two read 2.9 and 4.3 MiB/s wall against 1.7 and 1.6, 70 and 77 against 57 and 66 MiB per
  CPU-second. Both are of the order of the Reno-friendly bound (1.22 / sqrt(p) datagrams a round trip, 2.6 MiB/s);
  one round's slope is noisy under loss (msquic's ACK slope read -7 once). The 7.3 against 91 MiB/s was netem
  dropping whole trains.
- Lossless, six runs (two at 16 and 128 MiB): crd-net 48 to 93 MiB/s wall, msquic 108 to 116. crd-net's window
  closed at 19 to 28 MB with one reduction at most, its smoothed RTT at 37 and 42 ms in the run that read it: a
  standing queue of about 20 ms. A fixed 4 MiB stream window (16 and 128 MiB) read 61. This gap is open.

## Next

1. The lossless split link's wall rate (48 to 93 against 108 to 116 MiB/s): first a stable reading (the median wall
   over more rounds), then which limiter held the sender while its window is far above the path (stream credit,
   the send buffer, or the standing queue's round trip).
2. The dry reading: rise-only kept off a 1 ms host whose window fits (why it drops 60), then version 10 and the drain.
3. The drain trace (one equal-drop 60 Hz row's cap against HEAD's).
4. CI: the LEO learned-case times in the first finished run containing 1445af13; the first finished runs containing
   550cdf96, a431b572 and this batch's commit.
