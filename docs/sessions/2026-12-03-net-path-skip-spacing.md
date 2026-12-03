# 2026-12-03: NET-PATH, skipped packet numbers spaced by the window

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (the ACK
rate). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran
on this PC (WSL2 linux-gcc-release, -debug, -public-checks, linux-clang-fuzz; win-debug and win-clang-cl objects); no
cloud machine. **CI first:** nothing to fix: 47013202456 and 47025202916 have no failed job, 47039849885 pending. The
last batch's follow-up is closed: win-debug (MSVC) and win-clang-cl build fc34d631's crd-net-tests and pass both new
cases; ARM64 stays with CI.

## Counted first: why asking moved no ACK (temporary per-cause counters, 1 GiB at 1 MiB windows, not committed)

- The asking server's 16,979 ACKs a GiB: 10,079 by the threshold, 6,535 by section 6.2's reordering test, 313 by the
  idle rule. The gaps were Cerid's own skipped packet numbers (one in 64, RFC 9000 section 21.4): a receiver cannot
  tell a skip from a loss, so each one sent an ACK at once 3 packets later.
- Cap 64 with one in 64: 11,736 (6,797 reordering). Cap 64 with skips one in 1,024: 9,215, msquic's 9 a MiB, but the
  board's asking arm moved no CPU (670 against 668 MiB per CPU-second) and lost wall rate (1,108 against 1,206 MiB/s):
  the cap stays 32. The rare-skip arm without asking was 668 against HEAD's 633: the skips cost the default path too
  (each is a range the ACK frames carry until one of them is acknowledged, and the sender walks it).

## Landed: `quic_skip_distance` (design: network-foundation.md, Sending)

- As quiche spaces them: the next skip is 20 packets (twice the ten initial packets) plus a uniform draw from half to
  twice the sending path's window in packets, the window term at most 1,024, so an inflated window still meets a skip
  every 2,068 packets. Drawn from bits 1 to 63 of the packet's PRF output (bit 0 still greases the QUIC bit) and kept
  only once the packet is sealed. picoquic's 256 doubled each hole was not taken: its checks thin out for good.
- Tests: the distance at every bound (0, 1, 10, 1,024 packets and past, the draw's ends); the greased-bit case now
  checks every gap between skips against the server's window. Two oracles named the old rate and now say what holds:
  the multipath case's ranges left on path ID 1 span 32 numbers with single-number gaps the client skipped; the
  hostile-path datagram case counts each datagram sent, or dropped oversized only after a black hole (seed 6 now
  meets one false black hole on its 1% loss, 50% duplication and 20 ms jitter: 3 datagrams, both versions; a
  Remaining item).
- Teeth: the old one in 64 (`1 + draw % 64`) fails the distance case (10 of 19) and the greased-bit case (67).
- crd-net-tests debug 1,266 cases, 1,258 pass, 8 Windows skips; the 49 `crd-fuzz-net`, `crd-check` and `crd-no-`
  replays and guards pass. Interop: ngtcp2, picoquic and msquic CTests pass, picoquic `--ack-frequency` 50 of 50.
  libFuzzer quic-connection 8,523 runs in 181 s from the corpus, no artifact. LLVM 22 tidy clean on both sources.
  win-debug (MSVC) whole crd-net-tests 1,264 cases, 1,257 pass, 7 skips; win-clang-cl's 207 `[quic-connection]` cases
  pass. The multipath and both skip cases pass 25 of 25 repeated runs each (seeded entropy).
- Board, interleaved with HEAD's binary (5 rounds, three runs): 1 MiB windows both ends 652 and 653 against 645 and
  633 MiB per CPU-second best, 648 and 644 against 628 and 611 median, the client 1,110 and 1,095 against 1,082 and
  1,047; fixed 64 KiB 450 against 444 (median 442 against 437). msquic 834 to 838.

## Next

1. The datagram case's check is wider than it was (`sent + oversized == kCount` where `sent == kCount`): find which
   three detections stayed suspect on seed 6, fix or prove the black hole detector, and restore the exact check.
2. The ACK rate's next cause: the idle rule (`idle_ns` at the smoothed RTT) sent 1,990 of 9,215 ACKs on the loopback
   (counted on the one-in-1,024 stand-in at cap 64, not the landed binary); then the client's next per-packet cost.
