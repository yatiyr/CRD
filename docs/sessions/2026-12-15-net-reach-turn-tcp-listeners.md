# 2026-12-15: NET-REACH, the TURN server host's TCP listeners

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 7](../design/network-foundation.md#turn-host).
Follows [TURN's messages on a stream](2026-12-15-net-reach-turn-stream-frames.md). RFC 8656 sections 3.1 and 15.

- **CI:** nothing from this track. The newly finished reds of 49345283747 (linux-gcc-public-checks, linux-clang-tsan)
  and 49356378314 (clang-cl, three linux-gcc lanes, linux-gcc-arm64-asan, win-shipping) fail only on the register's
  Sudan entry; linux-gcc-asan also shows registered TP-5. S/RES/2841 (2026) is still in neither the UN library nor
  ODS. 49399653981 is still queued: nothing dispatched or cancelled.
- **One wait:** `SocketPoller` adds stream listeners and stream slots to the `DatagramPoller` seam, with a wait whose
  reports name their kind. `HostPoller` (socket_poller.hpp, replacing `UdpPoller`) keeps all three as token ranges
  of one ready set; the Windows poll set finds each token's note by range.
- **The host:** `TurnHostConfig::tcp_listeners`; each connection is the server's listener 8 + its slot. Messages go
  in Not-ECT. One longer than `stream_message_bytes` is read past; a stream that frames nothing is reset. So is a
  connection without an allocation for 30 s (from its accept, or from the allocation's end, which `TurnUsage`'s new
  5-tuple names) or one inside one message for 10 s. A spare slot resets connections past `connections`. Writes are
  queued whole, padded, and flushed at the turn's end or on writability; relayed data is queued only while 4 KiB
  stay free for answers, and a connection is read only while they do. A close ends the allocation first.

## Evidence

- linux-gcc-debug: all of `crd-net-tests` (1,588 cases, 1,580 pass, 8 skipped), the `[.netns]` cases under
  `unshare -Urn` (24), the eight `crd-fuzz-net-(turn|ice)*` corpora, and the lane's `crd-no-*` and `crd-check-*`
  guards but `crd-check-registers` (18 of 18).
- win-debug (MSVC) and win-clang-cl: `[udp-poller]`, `[socket-poller]`, `[turn-host]` and `[turn]` pass (74 cases),
  MSVC under all three ready-set hosts (completion port, `CRD_NET_STREAM_QUEUE=afd` and `=0`). LLVM 22.1.8 tidy is
  clean on all ten changed C++ files.
- Windows found two test assumptions: a close with a byte unread resets (the case now reads it), and a refused
  loopback connect takes Windows about two seconds of retries (the case waits ten).
- New cases: three `[socket-poller]` (one wait over all kinds, interests, pause, FIN and reset, bounds) and six
  `[turn-host]` over TCP. The flood case holds the connection's writes through a wrapping poller, so the counts are
  exact: 3 of 20 Data indications are queued and 17 are dropped whole, and a request still gets its answer.
- Seven mutants, each failing a case: Ect1 handed in, no answer reserve, an allocation's end not restarting the
  bound, an over-long message closing, no partial bound, no `on_closed`, no padding. The reserve mutant survived the
  first, kernel-buffered flood case (the kernel drained), so that case moved to the holding poller.
- TURN board (linux-gcc-release against f4b760229, `quic_board.py --guarded 2 --turn --baseline-turn`, 5
  interleaved rounds, two runs with the programs swapped), new/parent in MiB per CPU-second at both ends:
  - 1 MiB windows: relayed 803/794 and 803/794, without trains 684/703 and 701/686, without DF 726/717 and 727/723,
    allocated 864/845 and 865/859;
  - fixed 64 KiB: relayed 405/410 and 408/406, without trains 371/373 and 375/368, without DF 385/381 and 379/380;
  - the relay process alone, 1 MiB: relayed 3,090/3,104 and 3,311/3,138, without trains 1,687/1,795 and
    1,778/1,695 (the first-listed arm reads about 5% lower in both runs, whichever build it is), server relays
    3,201/3,202 and 3,372/3,211; 64 KiB: server relays 959/977 and 960/983 (-1.8% and -2.3%), relayed 988/969 and
    980/965.
  - No row loses more than 2% in both runs. A UDP-only host's turn changed only in converting a wait's slots into
    reports and in two empty-list checks.

## Next

Stream operations in `crd-fuzz-net-turn-host` over a scripted `SocketPoller`; then the client over a stream; then
TLS and DTLS.
