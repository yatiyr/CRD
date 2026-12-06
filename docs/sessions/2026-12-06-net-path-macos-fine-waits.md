# 2026-12-06: NET-PATH, macOS waits finer than a millisecond on kqueue's timer, and crd-net on the macOS lane

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (the
[receive-timestamp note](2026-12-06-net-path-receive-ts-heads-held.md)'s Next 2; the macOS waits had no batch). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" This PC only (WSL2
linux-gcc-debug); no cloud machine. **CI:** nothing to fix (47619381047: 2 win-asan jobs running, none failed;
47634932778 pending).

**What landed.** macOS has no `ppoll`, its `poll` counts whole milliseconds, and the host coalesces the timeouts of
`poll`, `select` and `kevent`. `wait_native` (every timed wait of one socket, a datagram set and, through it now, the
stream host's poll set on macOS) looks with `poll` first; with time left, `sleep_native` registers the entries' read and
write filters in a kqueue of the wait's own (`EV_RECEIPT`, so no pending event is taken) and sleeps beside an
`EVFILT_TIMER` of the time left with `NOTE_NSECONDS | NOTE_CRITICAL` (not coalesced), then `poll` looks again, so
`revents` stay `poll`'s. A filter the kqueue refuses (a closed descriptor) ends the sleep for that look to report; a
host that refuses the kqueue or its timer waits in `poll`. Linux and Windows are unchanged.

The macOS lane (`macos-x64-debug`, `CRD_MODULES=crypto,net`) now builds crd-net and crd-net-tests: until today crd-net
had never compiled on a host other than Linux or Windows. The three fine-wait cases (a TCP socket's and listener's,
the stream host's, a UDP socket's and set's) lose their Linux-and-Windows gate; their bound is unchanged
(`fine_wait_bound`: the host timer's own order statistic plus the wait's work, a millisecond at most unless the host's
timer took one), fixed before any macOS value exists.

**Evidence (this PC).** Every source of crd-net, crd-hesap-net and crd-math and every crd-net test and fuzz target
was syntax-checked as macOS (`-fsyntax-only` on WSL's clang 18 with the tsan tree's flags, `-U__linux__ -D__APPLE__`,
Darwin's `sys/event.h` and `TargetConditionals.h` declared in a scratch stub; Linux's headers and libstdc++ stand in
for Darwin's and libc++, so nothing here ran or linked as macOS): one test failed (`test_udp.cpp`'s CE train left
`sent` unused off Linux and Windows; it now checks macOS's per-datagram send, no train counted), and `SO_NOSIGPIPE` is
the only symbol Linux's headers lack. linux-gcc-debug: the stream socket, stream host and UDP files pass twice (62
cases, `[.netns]` aside), the socket's 300 us wait's 16th shortest 0.375 ms beside the host timer's 0.355. The macOS
runner's first run holding this commit is the proof of the wait and of crd-net's cases there; it is read first next
batch.

## Next

1. CI: the first finished run holding this commit, its macOS lane first (crd-net's first build and run on Apple Clang:
   fix every red, compile or case; the fine-wait cases have teeth there only where the host timer's statistic stays
   under 1 ms, so read their times and make them visible on a pass if they are not), then MSVC, clang-cl, ARM64 and
   ASan for 61c45b5a onward. Fix any red first.
2. The regression (never regress): D2 with every packet a frame acknowledges stamped (the log's cap raised past 32 in
   the arm); if it fails the gates, the receive-timestamp line closes with that evidence. Then real socket stamps
   (`SO_TIMESTAMPNS`, `SIO_TIMESTAMPING`, `SO_TIMESTAMP`) and a bound on the turn wait for a peer without the
   extension. The oracle must pass in both configurations before it lands.
3. macOS, after the lane is green: the stream host's ready set on kqueue (queued, as epoll and the completion port),
   in place of the O(live connections) poll set; with it, an entry with no interest woken by its hang-up (the poll
   set's kqueue sleep registers no filter for it, so it is seen at the next look).
4. Carried: the growth rule (whole-burst note's Next 3); the startup chain's arm D on arrival times; the frame-host
   note's Next 3; the version 14 guard note's Next 2-4; the coarse share's host interleave; the random-loss note's 1%
   row (the server's train first) and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
