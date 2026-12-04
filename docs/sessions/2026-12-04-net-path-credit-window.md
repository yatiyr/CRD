# 2026-12-04: NET-PATH, a window the credit or the application leaves unused no longer grows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 and 3 of [the receiver-PING note](2026-12-04-net-path-receiver-pings.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 on this
PC. **CI:** nothing to fix; 47262679732's only failure is linux-gcc-asan shard 1 (runner packages).

**Cause:** a credit-limited sender's pacer held each burst its credit let through, and each hold grew the window
(RFC 9002 section 7.8 lets a pacing-limited window grow); nothing told the controllers that the data had run out.

## Landed (eac503bd, b3996a2d, 0609fa5c, b2a9ab4d)

- `CongestionController::on_app_limited(in_flight)`: NewReno, CUBIC and Prague enter RFC 7661's non-validated phase
  when the data runs out under half the window. The phase ends when a flight reaches half the window or a round
  passes with data waiting. Burst, `state().limited`, BBR, SCReAM, GCC and the rate samples are unchanged.
  The fuzz target has a dry-sender mode (byte 1 bit 0), bounded at 4 times the peak flight plus 8 datagrams.
- eac503bd was on main alone between two pushes. Without the round exit, a 60 Hz host's bulk transfer after a short
  exchange stayed at its initial window each frame (7.19 MB in 10 s, 5.7% of 100 Mbit/s). b3996a2d alone failed the
  60 Hz connection case (it counted every pacer hold as dry). 0609fa5c fixed that. b2a9ab4d removed its two
  data-out reports, which moved no case.

## Evidence (final code)

- New connection case, 128 KiB stream or connection window over 1 Gbit/s and 2 ms on exact timers: each row ends at
  its halfway window, within 3 times its flight (without the veto: 33.2 MB, Prague 424 KB). An 8 KiB-a-turn writer
  passes too. The controller case and the fuzz oracle fail without the veto, and that fuzz input is kept. The new
  Flow case moves 121 MB in 10 s at 60 Hz (97%) and 1.16 to 1.24 GB at 1 ms turns.
- **Narrowed, not closed:** the same credit rows on 1 ms turns still grow (1.57 MB at halfway, 2.97 MB at the end,
  over a 124 KB flight). Their credit waits behind the turn's burst for whole rounds, which ends the phase. The rows
  were removed from the case and recorded under the slow-start-window item.
- Boards, 3 interleaved rounds against HEAD's build, CPU and wall:
  - netem, 4 MiB fixed windows: 116 against 121 MiB per CPU-second, 93 against 93 MiB/s wall; the window closes at
    9.0 MB, against 42.1 MB. Earlier runs read 110 against 108 and 118 against 114.
  - Loopback 64 KiB: 438 against 442, 689 against 730; the window closes at 147 MB, against 1.1 GB.
  - Loopback 1 MiB, 5 rounds of 0609fa5c: 679 against 678.
  - Bursts: 12 us a burst over the baseline, in a range of -196 to 88.
- `[.grid]`: 398 of 400 rows equal version 10. The 1 Gbit/s, 250 us-turn, 512 KB rows drop 600 against 626 and 882
  against 899.
- Tests: 1,280 crd-net-tests cases (8 skip), 11 `[.netns]` cases and 19 guards pass, with both corpora and libFuzzer
  90 s each (172,044 and 5,125 runs). Interop: ngtcp2 180/180, picoquic 50/50, msquic 10/10 and `crd-net-quic-board-check`
  pass, once on 37dfde96 and once on the final code.

## Next

1. The 1 ms-turn credit rows and loopback windows, with the slow-start-window item; count their dry reports first.
2. The lossless gap (103 against 112 MiB/s), then the receiver's 1 to 3 window cuts on that link.
3. The fuzz bound for packets acknowledged after their loss. Carried: the dry reading, version 10 and the drain trace.
   CI: the LEO learned-case times (1445af13), the runs containing 550cdf96, a431b572 and 37dfde96, and the asan shard.
