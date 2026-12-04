# 2026-12-04: NET-PATH, a window the credit or the application leaves unused no longer grows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 and 3 of [the receiver-PING note](2026-12-04-net-path-receiver-pings.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this
PC (WSL2 linux-gcc-debug, -release, -public-checks, linux-clang-fuzz). **CI:** nothing to fix; scheduled run
47262679732 has only its linux-gcc-asan shard 1 failed (runner packages), 18 jobs still running.

**Interop first (Next 1):** HEAD (37dfde96) passed ngtcp2 180 of 180, picoquic 50 of 50 and msquic 10 of 10 once;
the final change passed them once more.

**Cause (Next 3):** a credit-limited sender's pacer held each burst its new credit let through, and each hold grew
the window (RFC 9002 section 7.8 lets a pacing-limited window grow); nothing told the controllers the data had run out.

## Landed

- eac503bd: `CongestionController::on_app_limited(in_flight)` (no-op default). NewReno, CUBIC and Prague enter RFC
  7661's non-validated phase when the data runs out under half the window. Burst, `state().limited`, BBR, SCReAM, GCC
  and the rate samples are unchanged. The bottleneck fixture reports it; the congestion fuzz target gains a
  dry-sender mode (byte 1 bit 0) whose oracle bounds the window by four times the largest flight and eight datagrams.
- That alone held a 60 Hz host's bulk transfer after a short exchange (four initial windows) at its initial window
  a frame: 7.19 MB in 10 s, 5.7% of 100 Mbit/s (a pre-push review asked for the case; the push had gone out).
  b3996a2d and 0609fa5c: the phase also ends after a round with data waiting; a pacer holding only control
  frames counts as the data running out (`QuicStreamSet::has_data()`, `QuicPathControl::on_data_out`).

## Evidence

- New connection case (1 Gbit/s, 2 ms; 128 KiB stream or connection window on exact timers, an 8 KiB-a-turn writer
  on 1 ms turns; NewReno, CUBIC, Prague): each ends at its halfway window, within 3 times its peak flight. Without the
  veto 23 checks fail (33.2 to 34.8 MB over 112 to 137 KB flights). The controller case fails 9 checks without it;
  the fuzz oracle failed in 150 s (input kept in the corpus). The new Flow case keeps 121 MB in 10 s (97%) at 60 Hz
  and 1.16 to 1.24 GB at 1 ms turns. Without the round exit it moved 7.19 MB. The same credit rows on 1 ms turns
  still grow (3.0 MB over a 124 KB flight): their credit waits behind the pacer's turn burst for whole rounds.
- Boards against HEAD's build: loopback 1 MiB, 5 rounds, 679 against 678 MiB per CPU-second (wall 1,202 against
  1,223); 64 KiB fixed, 3 rounds, 441 against 444 (693 against 698); netem 1 Gbit/s, 10 ms, 4 MiB fixed windows
  110 against 108 (90 against 93 MiB/s), window at close 9.4 against 41.9 MB. Loopback windows still close at 158 MB
  to 1.1 GB; their cause is not measured.
- `[.grid]`: 398 of 400 rows equal version 10's; the 1 Gbit/s, 100 us, 250 us-turn, 512 KB rows drop 600 against 626
  (NewReno) and 882 against 899 (CUBIC) at an equal share and reductions.
- All 1,280 crd-net-tests cases pass (8 skip, Windows only), the 11 `[.netns]` cases under `unshare -Urn`, the 19
  guards and both corpora; libFuzzer 150 s each: congestion 271,955 runs, connection 7,524, clean.

## Next

1. The 1 ms-turn credit rows' growth and the loopback windows, with the slow-start-window item (count dry reports).
2. The lossless gap (103 against 112 MiB/s): 772 against 737 datagrams a MiB, then the standing queue.
3. The receiver's window cut 1 to 3 times on the lossless split link (datagrams sent against received).
4. Carried: the dry reading, version 10 and the drain trace; CI: the LEO learned-case times in the first run
   containing 1445af13, runs containing 550cdf96, a431b572, 37dfde96, and 47262679732's asan shard rerun.
