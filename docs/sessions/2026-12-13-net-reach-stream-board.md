# 2026-12-13: NET-REACH, the stream host board and a ring wait that sleeps through ends

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), after slice 15 ([S87](../design/network-foundation.md#turn-host)).

**CI first.** In 49011768636 (fba33a366), all 29 failed jobs were read. Every one fails only the register tests or
TP-5 (MikkTSpace); win-tidy's two findings were fixed earlier, in 1f401a2bd. The one exception was linux-gcc-asan
1/2, which failed `test_udp_ring.cpp:680` (seed 3060456244): a ring socket's wait said readable with nothing to read.
S/RES/2841 is still unpublished: on 2026-12-13, ODS answers its symbol with HTML and 2840's with a PDF.
49041920488 and 49041909402 are still queued.

## What landed

- **Ring wait.** The host cancels a receive when the thread that armed it ends, and posts that end after the thread
  is gone. A wait that wakes on such ends alone now reads them and sleeps on for the time left: the socket's own wait
  (`wait_ring`) and a set's wait (`DatagramSocket::waited` now returns false). `UdpSocket::settle` reads up to the
  first datagram or error, which stay for `receive`; a report is noted.
- **`crd-stream-board`.** TcpPoller or QmuxHost (over TLS) echoes between two threads of one process; the CPU it
  counts is both ends'. Added `quic_board.py --baseline-plain` (the baseline build's arm without offloads).
- **Refused ports.** A `[.netns]` case raises `ip_unprivileged_port_start` to 1100 and drops CAP_NET_BIND_SERVICE.
  Draws in 1024..1099 then meet `Permission` and are drawn again until 1100 binds.
- **DF oracle.** `crd-fuzz-net-turn`'s DF oracle is now two-sided: DF exactly when a Send asked it of a server that
  understands it, to an IPv4 peer. The new seed `dual-df-v6` sends with DF to an IPv6 peer and to an IPv4 peer.

## Evidence

- Stream board, 97c78b8f3 over c167da76f, exchanges per CPU-second (ab-board.py, band 2%), runs 1 and 2:
  - WSL epoll (CPUs 6,7): poller 64 connections 1.005 and 0.998; poller 1 connection 0.9995 and 0.9964; qmux 64
    connections 0.9995 and 1.003; qmux 1 connection 1.007 and 1.010.
  - Windows win-release: completion port 1.004, 1.000, 0.9965 then 1.000, 1.045, 0.9859; AFD 1.007, 0.9824, 1.000
    then 0.986, 1.004, 1.003; poll set 1.004, 0.9871, 1.000 then 1.008, 1.009, 1.003 (rows: poller 64, poller 1,
    qmux 64).
  - No row is beyond 2% in both runs. Windows counts CPU in 15.6 ms ticks, so many of its intervals straddle the band.
- UDP rows, 64 guarded sessions and none, head/base MiB per CPU-second, both orders: 1 MiB 863/857 and 882/876,
  guarded 860/861 and 867/873; fixed 64 KiB 531/529 and 526/527, guarded 530/524 and 514/524.
- Final ring code over 97c78b8f3: 1 MiB 891/880 and 902/877, ring arm 354/352 and 352/353; fixed 64 KiB 533/541 and
  533/539, ring arm 284/287 and 288/285. Every row meets the two-run 2% rule.
- Tests on linux-gcc-debug: all of `crd-net-tests` (1,474 cases), every `[.netns]` case (19), the ring cases 30 times
  over, guards, source routes, board CTests. Tests on win-debug: `[udp]`, `[udp-poller]`, `[turn-host]`,
  `[io-loop]`. LLVM 22 tidy is clean against both compile databases. One full run failed the fine-wait timing case
  (202 us against its 250 us floor); 15 reruns passed.
- `crd-fuzz-net-turn-libfuzzer`: 298,189 executions in 421 s, no finding.
- Mutations, all caught: no read of ends after a wake (socket 3 of 3, set 3 of 3, before the redesign too); a
  `Permission` draw not drawn again; section 13 removed; section 14's DF dropped (the last two by the committed
  corpus alone).
- Equivalent, so no test can catch them:
  - The note `UdpPoller::receive` clears saves one `WSAPoll(0)`. That look clears every note, owes again only what it
    saw, and leaves the event `WaitForSingleObject` already took.
  - A watch armed again after `settle` reads a report adds nothing. The ICMP error that queues a report also sets the
    socket's error and ends the receive, so the next wait arms both again or waits on the socket's own POLLERR.
  - No host ends a receive with a real error, so none reaches `settle`'s stop.
