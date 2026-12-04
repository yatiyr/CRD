# 2026-12-04: NET-PATH, a pacer hold whose waiting data cannot fill half the window grows nothing

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the credit-window note](2026-12-04-net-path-credit-window.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 on this
PC. **CI:** nothing to fix. 47265327955 (2570fe9c, so 550cdf96, a431b572 and 1445af13) has no failed job yet; the LEO
learned case takes 13.9 to 16.7 s on release lanes and 104 to 180 s on the ARM64 debug lanes, all passing.
47262679732's failed asan shard (runner packages) was rerun (attempt 2). 37dfde96 and eac503bd have no finished run.

**Cause:** on 1 ms turns a 128 KiB credit burst waits behind the pacer's turn burst for whole rounds. Each such hold
had data waiting, so it counted as pacing limited and the window grew to 2.97 MB over a 124 KB flight.

## Landed

- `QuicStreamSet::ready_bytes(route, enough)`: lost stream data (any credit) plus data never sent within both credits,
  counted up to `enough`. `QuicConnection::pacer_held` runs only at a pacer hold with room in the window. When the
  flight plus that data and the queued datagrams (a datagram each) stay under half the window, it reports the whole
  through `QuicPathControl::on_paced_dry` to the controller alone. That is RFC 9002 section 7.8's "would have fully
  utilized the congestion window without pacing delay", with RFC 7661's half. Rate samples, BBR and the burst bound
  are unchanged; a hold with megabytes waiting (the 60 Hz bulk case) stays pacing limited.

## Evidence

- The two 1 ms-turn credit rows are back in the credit case: on HEAD NewReno and CUBIC fail (window 2,971,488,
  halfway 1,565,728, peak flight 123,648); with the fix all 15 rows pass (window equal halfway and within 3 times
  the flight). New stream-set case: lost, fresh, both credits, `enough` and pinned routes.
- Release: 1,281 crd-net-tests cases pass (8 skip); `[.grid]` equals version 12 on all 400 rows.
- Boards (interleaved, against HEAD's build unless named):
  - Loopback 64 KiB, 5 rounds: 435 against 434 MiB per CPU-second, 658 against 654 MiB/s wall; the window closes at
    175 KB, against 153 MB. Against the build before eac503bd: 432 against 440, 714 against 671 wall (1.09 GB).
  - Loopback 1 MiB, 5 rounds: 662 against 660, 1,176 against 1,150 wall; 2.27 MB and no reduction, against 4.54 MB
    and 6.
  - netem 1 Gbit/s 20 ms, 4 MiB fixed windows: 3 rounds 110 against 115 (median 107 against 112), 93 against 92 wall;
    5 rounds 112 against 119 (median 110 against 109), 100 against 92 wall, smoothed RTT 22.5 against 30.2 ms. With
    the arms swapped (HEAD in the first slot), 5 rounds: HEAD 111 (median 110, client 324) against the fix's 113
    (109, client 325). The second slot read higher in all three runs: the gap follows the slot, not the build.
  - Bursts, 3 rounds: 32 us a burst over HEAD, in a range of -97 to 139.
- Debug: 1,281 cases pass, 11 `[.netns]` cases and 19 guards; both fuzz corpora replay and libFuzzer ran 90 s each
  (162,183 and 5,176 runs), clean. Interop: ngtcp2 180/180, picoquic 50/50, msquic 10/10 and the board check pass.
- The fuzz dry bound (4 times the peak flight plus 8 datagrams) tightened to 2 times fails within 180 s on an input
  of sends, ACKs, three losses and a hold, with no late acknowledgement: the window that held a send grows two
  rounds on, as the oracle's comment derives. Packets acknowledged after their loss (operation 4) run under the
  4-times bound: the corpus holds two dry NewReno inputs with it (d53126fc, seed-3a00952), replayed clean, and
  libFuzzer mutates from them. That Next item is closed with no change.
- The dry reports were not counted; the rows failing on HEAD and passing with the fix stand in for that count.

## Next

1. A case that fails without each untested branch of `pacer_held`: the queued-datagram term (a bulk datagram
   sender on 1 ms turns keeps growing; a few datagrams under half the window report dry) and the yielding path's call.
2. The lossless gap (103 against 112 MiB/s), then the receiver's 1 to 3 window cuts on that link.
3. The slow-start window under a pacing-limited flight with data waiting (17.8 MB over 3.0 MB at 1 Gbit/s, 1 ms
   turns; the 60 Hz connection's 5 MB over 0.7 MB).
4. Carried: the dry reading, version 10 and the drain trace. CI: 47265327955's win-debug, win-asan and
   clang-cl jobs, 37dfde96 and eac503bd onward when a run finishes, and the asan shard rerun (attempt 2).
