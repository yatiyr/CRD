# 2026-12-04: NET-PATH, sub-millisecond wait checks judged beside the host's own timer

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND
GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (win-debug, win-asan, WSL2 linux-gcc-debug); no cloud machine.

**CI first:** 47013202456 (win-asan, `crd-net-stream-poll-set`): the fourth shortest of 16 fine waits (300 us) took
1,433,300 ns against 1 ms. The case ran beside the ConcurrentQueue and allocator stress tests; the default arm of the
same case passed 4 s earlier. The engine's wait (the set's event beside the thread's high-resolution timer) is sound.

## The check

`tests/foundation/net/fine_wait_fixture.hpp`: `HostTimer` waits on the host's bare timer (Windows: the case's own
`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` timer, not crd-net's; POSIX: `sleep_for`), interleaved with each round's waits
(before them in even rounds, after in odd). `fine_wait_bound(host, fine)` is the host statistic, its lateness past
300 us again (independent order statistics of randomly delayed waits differ by up to that) and 250 us of work, never
above 1 ms unless the host's timer took 1 ms; no timer leaves 1 ms. The stream poller case now takes the 16th
shortest of 64, the UDP case the shortest of 64, each against the host's same statistic.

## Evidence (win-debug unless named)

- Quiet: poller 0.42 to 0.50 ms, host timer 0.33 to 0.50 ms; 0 of 30 rows fail. A first draft's reference read
  1.0 to 1.5 ms: the fixture lacked `crd/core/platform.hpp`, so `CRD_OS_WINDOWS` was undefined and it slept through
  `sleep_for` (whole milliseconds on MSVC). Fixed before any number here.
- 48 busy threads on 32 logical CPUs, 45 rows (both poller arms and UDP): the old fixed millisecond fails 10, the new
  bound 0. Over the 200 rows of three runs (16 rounds quiet, 64 rounds at 32 and 48 busy threads), the old bound fails
  16, a fixed 250 us margin 3, the lateness-scaled bound 0. Open band: a host statistic between about 0.53 and 1 ms
  keeps the 1 ms cap, so a wait over 1 ms there still fails as before (an earlier 16-round contended run: UDP 1,164 us
  beside a host 820 us). Each failure now prints the host timer's statistic.
- Contended beyond win-debug (48 busy threads): win-asan 45 of 45 rows pass (quiet 45 of 45); linux-gcc-debug
  40 of 40 (quiet 40 of 40). No Linux sanitizer tree is built here; CI's lanes cover them.
- win-clang-cl builds and passes both cases; LLVM 22.1.8 tidy is clean on the three files; win-debug's `crd-check*`
  and `crd-no-*` CTest guards pass.
- Tooth: crd-net's waits without its timer (`wait_timer()` returning null) end on WFMO's 1 ms timeout at 0.87 to
  1.07 ms on this host (its timer resolution is raised), which the old millisecond passed for the UDP waits; the new
  bound (0.70 to 0.89 ms) fails all 9 rows. Dropping only the high-resolution flag changes nothing here (the raised
  resolution keeps 0.5 ms waits), so the tooth removes the timer. Restored and rebuilt.
- `[#test_stream_poller]`, `[#test_qmux_host]`, `[#test_udp]`: all pass in the default, poll-set and AFD arms;
  win-asan `crd-net-stream-poll-set`, `crd-net-stream-afd-poll` and both fine-wait cases pass; linux-gcc-debug both
  fine-wait cases pass six times (all 8 `[#test_udp]` failures are the `[.netns]` cases' `unshare`, which needs root).

## Next

1. Read the first finished win-asan run containing 5948b4bf; a fine-wait failure now names the host statistic.
2. The two LEO handover comparisons over every seed, then the bulk gap against msquic.
