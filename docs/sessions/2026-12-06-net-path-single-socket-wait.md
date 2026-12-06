# 2026-12-06: NET-PATH, Windows single-socket waits on AFD's poll

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (the
[frame-host note](2026-12-06-net-path-frame-host-window-runaway.md)'s Next 2: the Windows and macOS waits). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" This PC: win-debug, and
WSL2 linux-gcc-debug and -release (both rebuilt from the checkout first, which ends the held train-headroom arm in the
track trees). **CI:** nothing to fix: 47602339862 (35bbe059) passed; 47619381047 (0e8a5144) has no failed job.

**What landed.** `TcpSocket::wait` and `TcpListener::wait_readable` waited in `WSAPoll`, whole milliseconds to the
timer tick. A wait with time now makes AFD's poll (the request `WSAPoll` itself makes) on the thread's own
`\Device\Afd` handle with the thread's manual-reset event, and sleeps on that event beside the thread's high-resolution
timer (`wait_events`); a timeout cancels the poll and waits for its completion before the block and reply leave the
stack, and a poll that completed meanwhile reports what it saw. The poll registers nothing, so a `TcpPoller` watching the
same socket keeps its own; a look (no time), a host refusing the device and `CRD_NET_STREAM_QUEUE=0` keep `WSAPoll`
(that CTest arm, `crd-net-stream-poll-set`, now runs the socket cases too, so the timed `WSAPoll` wait stays proven).
Closing a socket from another thread while it waits stays outside the contract, as for every call on one socket. AFD's primitives moved from
`stream_poller.cpp` into `afd_poll.hpp` (one owner: the request, its events, the reply's readiness), which the stream
host's AFD arm and the single wait share. Linux and macOS are unchanged.

**Evidence.** The check was written and run against HEAD's engine first: 64 interleaved 300 us waits each for a
socket's bytes and a listener's connection, none early, the 16th shortest within `fine_wait_bound` of the host timer's
(the poller's fine-wait rule, unchanged).

| 16th shortest of 64 (win-debug) | host timer | socket | listener |
| --- | --- | --- | --- |
| HEAD, two runs (`WSAPoll`) | 0.54-0.57 ms | 1.03 ms (fails) | 1.28-1.37 ms (fails) |
| AFD's poll, five runs | 0.57-0.67 ms | 0.66-0.77 ms | 0.64-0.75 ms |
| Linux debug, two runs (`ppoll`) | 0.37 ms | 0.39 ms | 0.38 ms |

New cases also hold a wake for bytes, a connection and room that come mid-wait; at-once reports of room, bytes a read
left, the peer's end and a reset; 100 timed-out waits each followed by bytes and a connection the next wait sees at once;
and a watched socket's own wait (timed out, then woken) beside a `TcpPoller` in every queue arm (notifications, `afd`,
`0`). The stream, QMux, WebSocket and HTTP/2 files pass in all three arms on win-debug (205 cases), the stream and
QMux files on win-clang-cl and on both Linux lanes; the `crd-no-*`/`crd-check*` guards and both stream CTest arms pass;
LLVM 22 tidy is clean on every touched file.

## Next

1. CI: 47619381047's last jobs, then the first run holding this commit (MSVC, clang-cl, ARM64, ASan: the AFD wait runs
   on every Windows lane). Fix any red first.
2. Bulk gap (its two batches): the frame-host runaway, first why the 118,752-byte window sends two trains in a
   four-turn round (the held check keeps its bound), then the data-path jitter's reductions (RFC 8985).
3. Rotation: the startup chain next (its phase test and arm D); then the macOS waits, which first need crd-net and its
   tests on the macOS lane; BBR within one in three; the coarse share. Carried: the frame-host note's Next 3 and the
   [version 14 guard note](2026-12-06-net-path-v14-jittered-credit-guard.md)'s Next 2 to 4.
