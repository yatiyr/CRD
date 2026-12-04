# 2026-12-04: NET-PATH, a window the credit or the application leaves unused no longer grows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 and 3 of [the receiver-PING note](2026-12-04-net-path-receiver-pings.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this
PC (WSL2 linux-gcc-debug, -release, -public-checks, linux-clang-fuzz). **CI:** nothing to fix; scheduled run
47262679732 has only its linux-gcc-asan shard 1 failed (runner packages), 18 jobs still running.

**Interop first (Next 1):** HEAD (37dfde96) and then this change each passed the ngtcp2 (180 of 180), picoquic (50 of
50) and msquic (10 of 10) rows once.

**Cause (Next 3):** a credit-limited sender's pacer held each burst its new credit let through, and every such hold
grew the window (RFC 9002 section 7.8 allows growth when pacing limited); nothing told the window controllers the
data had run out under the window. On the 64 KiB fixed-window loopback board the window closed at 1.1 GB.

## Landed

- `CongestionController::on_app_limited(in_flight)` (no-op default). NewReno, CUBIC and Prague enter RFC 7661's
  non-validated phase when the data runs out under half the window and grow no more until a flight reaches half of it
  again; a window that holds a send ends it. Burst and `state().limited` are unchanged; BBR, SCReAM and GCC ignore it.
- `QuicPathControl::on_data_out`: `gate_data` reports the data running out also while the pacer is in debt (a
  sender with nothing to send is not pacing limited); the sampler's application-limited mark is unchanged.
- The bottleneck fixture reports it; the congestion fuzz target gains a dry-sender mode (byte 1 bit 0 for the window
  controllers) whose oracle bounds the window by four times the largest flight and eight datagrams.

## Evidence

- New case `a flight the peer's credit or the application holds under half the window...` (1 Gbit/s, 2 ms; 128 KiB
  stream or connection window, exact timers and 1 ms turns; an 8 KiB-a-turn writer; NewReno, CUBIC, Prague): every
  run ends at its halfway window and within three times its peak flight. Without the veto 23 checks fail: windows
  of 33.2 to 34.8 MB over flights of 112 to 137 KB, Prague's writer row 148,574 over 45,632. New controller case: 9
  checks fail without it. The fuzz oracle failed within 150 s without it; that input is kept in the corpus.
- Boards, 3 interleaved rounds against HEAD's build: loopback 1 MiB 688 against 680 MiB per CPU-second (wall 1,237
  against 1,213); 64 KiB fixed 457 against 455 (734 against 722), window at close 184 KB against 1.1 GB; netem
  1 Gbit/s, 10 ms, 4 MiB fixed windows 118 against 114 (94 against 91 MiB/s), window 9.4 MB against 44.5 MB with 0
  reductions against 1.
- `[.grid]`: 398 of 400 rows equal version 10's; the 1 Gbit/s, 100 us, 250 us-turn, 512 KB rows drop 600 against 626
  (NewReno) and 882 against 899 (CUBIC) at an equal share and equal reductions.
- All 1,279 crd-net-tests cases pass (8 skip, Windows only) and the 11 `[.netns]` cases under `unshare -Urn`, with
  the 19 `crd-check`/`crd-no-` guards and both corpora; libFuzzer 240 s each: congestion 482,996 runs, connection
  11,416, clean.

## Next

1. The lossless gap (103 against 112 MiB/s): 772 against 737 datagrams a MiB, then the standing queue.
2. The receiver's window cut 1 to 3 times on the lossless split link (datagrams sent against received).
3. Carried: the loopback 1 MiB sender's window (159 MB at close) belongs to the slow-start-window item; the dry
   reading, version 10 and the drain trace; CI: the LEO learned-case times in the first run containing 1445af13,
   runs containing 550cdf96, a431b572, 37dfde96, and 47262679732's asan shard rerun once the run ends.
