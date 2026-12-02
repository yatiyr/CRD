# 2026-12-02: NET-PATH, the Windows stream host waits to the high-resolution timer

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path).
Design: [stream host](../design/network-foundation.md#stream-host). All runs on this PC (win-debug, win-release,
WSL2 linux-gcc-debug); no cloud machine.
**CI first:** nothing to fix: 46929886502 (d9860bd1) has no failed job (win-debug still running), 46960359963
(61f77179) pending.

## Cause

`TcpPoller::wait` on Windows slept in `WSAPoll`, which takes whole milliseconds and ends on the timer tick. On this
PC (64 waits each, HEAD): a 300 us wait took a median 1,509 us and ended early at 213 us at the least; a 2.3 ms wait
took 3,017 us.

## Fix

- The set owns one event; every watched socket's network events set it (`WSAEventSelect`, read, write, accept,
  connect, close). A wait looks with `WSAPoll` and no wait; when nothing is ready it resets the event, looks again
  and sleeps on the event beside the thread's high-resolution timer (`wait_events`, as the datagram sockets do). A
  wake that finds nothing (a paused slot's bytes) waits for the time left. The borrowed listener leaves the event
  when the poller ends.
- `TcpSocket::write` retries a short send until the host refuses room: only that refusal arms `FD_WRITE`, and the
  QMux host marks a short write blocked and waits for writable.
- A turn with a ready socket costs the one look it did. A wait that sleeps looks twice before it sleeps and once
  after a wake, where HEAD's one `WSAPoll` slept, each look O(live connections), with a reset (110 ns against a 1.2
  to 1.6 us look of 2 sockets, win-release); not yet measured with hundreds of idle slots.

## Evidence

- Same 64 waits after the fix: 300 us, median 501 us, least 364 us; 2.3 ms, median 2,585 us.
- New cases in test_stream_poller.cpp: the sub-millisecond case runs on Windows too (the fourth shortest of 16 under
  1 ms, none early; HEAD's engine fails it), wakes within a second of a 5 s wait for bytes, a connection and room that come
  during it (room after a fill that stops at the first short write, as the QMux host does; this PC's loopback never
  sends short, so the case passes without the retry too, which holds Winsock's documented short send), a report left unread or crowded out of a full list returned by the next wait at once, a paused slot's
  bytes not ending a 60 ms wait early, and that slot reported at once when resumed.
- crd-net-tests win-debug: 1,243 cases, 1,236 pass and 7 skip, 2,101,012,621 assertions. linux-gcc-debug: 1,244
  cases, 1,236 pass and 8 skip, 2,104,317,649 assertions. LLVM 22 tidy clean on the three
  changed sources (Windows database); clang-format changes no added line.

## Next

1. The slow-start window held to the flight the burst leaves (the 60 Hz reductions and drops).
2. macOS waits (`poll`): crd-net first has to build on the macOS lane (its preset builds crypto only).
