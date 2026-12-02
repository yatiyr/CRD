# 2026-12-03: NET-PATH, the Windows stream host's ready set on a completion port

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path); design: [stream host](../design/network-foundation.md#stream-host).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (win-release, win-debug, WSL2 linux-gcc-debug); no cloud machine. **CI first:** nothing to fix: 46929886502
(d9860bd1) green; 46967898427 (1f47d44d) has no failed job, 13 jobs still running; 46970301614 (4d6f68d3) pending.

## Cause (operator's first item: 80ce8683's wake cost, measured)

80ce8683's shared event made a sleeping turn look over every socket three times (twice before it sleeps, once after
the wake), each look O(watched). Even its floor (reset, sleep, one look) stayed above one sleeping `WSAPoll`, so no
variant of it could meet 61f77179; the fix is a ready queue, as epoll is on Linux.

## Landed

- `TcpPoller` on Windows build 20348 and later: socket notifications on a completion port (`ProcessSocketNotifications`
  resolved at run time), level-triggered persistent registrations keyed by token and a generation a close moves on;
  a wait takes what is queued, sleeps in the port's wait until 16 ms before its time, then on the port beside the
  high-resolution timer. The port is checked as waitable when made; a borrowed listener's registration is removed
  before the port closes (bounded drain). `queued()` reports the path; `CRD_NET_STREAM_QUEUE=0` keeps the poll set,
  run by the new CTest arm `crd-net-stream-poll-set`.

## Evidence

Thread cycles per `TcpPoller::wait` (median of 10 interleaved rounds of 150 turns; two runs, run 1 / run 2), and the
wake's latency after the write (us). Woken: a byte written 200 us + 2 us per idle socket into a 5 s wait (long) or a
wait of that plus 1 ms (short); ready: the byte there before the wait.

| Idle | Path | Woken long | Woken short | Ready | Wake long us | Wake short us |
|---|---|---|---|---|---|---|
| 1 | port | 10,286 / 9,633 | 21,899 / 22,923 | 1,893 / 2,074 | 4.0 / 3.0 | 3.2 / 3.7 |
| 1 | event (HEAD) | 42,617 / 47,537 | 48,515 / 54,974 | 9,773 / 10,742 | 8.5 / 9.5 | 9.0 / 10.2 |
| 1 | WSAPoll (61f77179) | 16,949 / 17,654 | 30,521 / 33,795 | 17,575 / 16,585 | 3.7 / 4.0 | 3.7 / 3.8 |
| 64 | port | 11,240 / 11,367 | 24,946 / 25,454 | 2,099 / 2,322 | 3.6 / 4.1 | 3.7 / 4.4 |
| 64 | event | 175,315 / 175,897 | 180,646 / 182,522 | 49,879 / 52,112 | 26.1 / 25.8 | 25.9 / 27.1 |
| 64 | WSAPoll | 55,348 / 58,362 | 87,874 / 84,925 | 75,351 / 78,957 | 4.4 / 5.5 | 5.1 / 4.6 |
| 256 | port | 11,454 / 11,433 | 27,383 / 27,602 | 2,378 / 2,418 | 3.4 / 3.6 | 3.5 / 4.0 |
| 256 | event | 524,665 / 518,723 | 535,125 / 527,978 | 163,021 / 159,414 | 69.8 / 69.3 | 67.9 / 66.5 |
| 256 | WSAPoll | 176,917 / 172,937 | 221,883 / 217,621 | 200,900 / 197,341 | 6.4 / 6.8 | 5.8 / 6.7 |
| 1,024 | port | 14,960 / 15,650 | 34,309 / 35,422 | 3,317 / 3,300 | 4.1 / 4.5 | 3.3 / 3.7 |
| 1,024 | event | 3,793,057 / 3,782,416 | 3,856,019 / 3,832,945 | 1,249,330 / 1,233,928 | 475.2 / 471.4 | 473.6 / 472.6 |
| 1,024 | WSAPoll | 1,230,033 / 1,250,054 | 1,431,367 / 1,506,261 | 1,391,021 / 1,481,604 | 11.0 / 10.8 | 10.8 / 10.7 |

- The port meets or beats 61f77179 on every cost row in both runs; its 1-idle long wake (4.0 / 3.0 us against 3.7 /
  4.0) is within the spread. The event rows are the poll set's, still live before build 20348 (Next 1).
- New cases: `queued()` per host and switch; a listener serves a second poller after the first ends (fails with the
  removal skipped); every allocator refusal with a listener on the set; a closed slot's unread bytes not reported for
  the socket that takes it (no stale report came on this build without the generation either); bytes for a slot
  reported writable each wait are reported readable within two waits.
- win-debug: crd-net-tests 1,245 cases pass (7 skip, 2,101,011,860 assertions) before the last four cases; `[poller]`
  on both paths, CTest `crd-net-stream-poll-set` and the `crd-no-*`/`crd-check*` guards pass after; linux-gcc-debug:
  the stream, QMux host and socket files pass. LLVM 22 tidy clean; clang-format changes no added line.

## Next

1. The poll set's sleeping turns on hosts before build 20348 and under `CRD_NET_STREAM_QUEUE=0` stay a live
   regression against 61f77179 (the event rows above). Then `TcpSocket::wait` and `TcpListener::wait_readable` on
   the fine wait, without taking a poller's socket off its port.
