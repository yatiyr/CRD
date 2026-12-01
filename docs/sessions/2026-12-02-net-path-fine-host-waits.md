# 2026-12-02: NET-PATH, host waits finer than a millisecond

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), after Next 1 of [the drain read](2026-12-02-net-path-turn-drain-read.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (WSL2 linux-gcc-debug and -release, win-debug); no cloud machine. **CI first:** nothing new to fix. 46737169363's
one failure is still the cut Vulkan SDK download that e58dbfbd retries; 46742957656 (b89cbe5d) was cancelled.

## Landed

- `wait_native()` waits in `ppoll()` on Linux and Android, to the nanosecond within the thread's timer slack. Before,
  `poll()` rounded every wait of `IoLoop::run` up to whole milliseconds, so a 300 us pacing wait took 1 ms or more.
- On Windows, `wait_events()` adds the calling thread's high-resolution waitable timer to the wait. The timer is
  created once per thread with `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` and re-armed each turn. A wait no longer ends
  on the 15.6 ms timer tick. A host without such a timer waits whole milliseconds, as before.
- On Linux, `TcpPoller::wait` waits in `ppoll()` on its epoll descriptor and then takes the ready events without
  waiting. `epoll_wait()` waits whole milliseconds.
- WSAPoll (the stream host on Windows) and every macOS wait (`poll()`) still wait whole milliseconds. They stay in
  Remaining.

## Evidence

- New tests take the shortest of 16 waits of 300 us. A UDP socket and a two-socket `SocketSet` (Linux and Windows)
  each end under 1 ms; so does a Linux `TcpPoller`. The lower check is 250 us, because the wait times itself on
  TickClock and the test on steady_clock. Teeth: with the old waits, all three "under 1 ms" checks fail on Linux.
- crd-net-tests passes in full: linux-gcc-debug (1,209 cases) and win-debug (1,207 cases).
- Release board against HEAD, five interleaved rounds per window size: 1 MiB windows 1,035 against 1,034 MiB per wall
  second; 64 KiB windows 685 against 654. No wait timed out in either run, so every wait ended on data and the board
  does not exercise this change: the difference is scatter. A paced host's turns are not measured yet.

## Drain reader, Next 1 (measured, not landed)

A burst that carries a byte-exact cap's remainder from turn to turn reproduces the expected averages. With the reader
as it is, though, it put drops back: the 1 Gbit/s 1 ms-turn rows over 20 ms fell from 96.17% (0 drops) to 81.35% (85)
for NewReno at 256 KiB, and to 92.58% (90) at 512 KiB. The reading has to be within about 80 bytes before a carry
pays. Both variants (v8 and v9, the carry) are kept outside the tree.

## Next

1. CI first: read the first finished run containing this commit on win-asan, clang-cl, ARM64 and macOS. Check that
   the new wait tests' "under 1 ms" holds on the hosted machines.
2. A paced host on real kernel sockets (netem rate under `unshare -Urn`), before and after the finer waits: its
   measured turn, trains a turn and rate. Real hosts now run in the sub-millisecond-turn regime.
3. NET-PATH: the drain reader within 80 bytes (the total bytes over the counted span, not a mean of instants); then
   the carry, and the storage held under a third of GCC's slot.
