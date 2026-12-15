# 2026-12-15: NET-STD, receive timestamps moved to draft-ietf-quic-receive-ts-04

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Closes the item [the light review](2026-12-15-standards-register-light-review.md)
named: the code and pin move from -03 (expires 2027-01-21) to -04 together. Design: [S73](../design/network-foundation.md#receive-timestamps).

- **CI:** nothing from this track. The new reds (win-arm64-debug in 49356378314 and schedule run 49361704803) fail
  only on the Sudan entry. S/RES/2841 (2026) is still HTML in ODS. Nothing dispatched or cancelled.
- **Read:** -04 in full from www.ietf.org/archive/id (29498 bytes, SHA-256 `a57d416c…6574a3`), against -03
  (25604 bytes, `03387cf5…8e75`).

## What landed

- **Wire:** each range now carries an Additional Timestamp Delta Count, and -03's empty range is malformed.
- **Identifiers:** the parameters are now 0x1fed5311 and 0x1fed5312, moved through the register. A peer sending -03's
  identifiers negotiates nothing. Those two were the only read identifiers of the reserved form, so a build-time check
  (`reads_no_reserved_identifier`) replaces the GREASE writer's skip loop.
- **Errors:** a frame never asked for is PROTOCOL_VIOLATION (section 6; it was FRAME_ENCODING_ERROR). A time past
  2^62 - 1 us is FRAME_ENCODING_ERROR (section 6.1), and the 2^62 ns limit stays the MAY-ignore case.
- **Section 7.3, written and reverted:** the tighter bound (the latest receive time less the least one-way delay at
  most now) holds only when `now` is no older than the frame's arrival. `IoLoop::poll` samples its time once before
  its receives, so a datagram arriving during the turn reads an older `now`, and honest frames could be refused there.
  -03's spread check stays until receive times are fresh (S73).

## Evidence

- linux-gcc-debug: the full `crd-net-tests` (1574 cases, 8 skipped) and the three corpora pass, and the section 8
  examples match byte for byte. The generated seeds are committed, four under their existing SHA-1 names. A new codec
  seed holds section 8's second example.
- **The reverted bound (bf62b2736):** on exact simulated clocks it refused no honest frame. Instrumented, it refused
  6 in the suite, all crafted, and 1 in the recovery corpus (synthetic times, which -03 refuses too). On -03's check
  its four new checks failed.
- **Mutants caught:** -03's count in the reader (the new codec seed) and the 6.1 bound unshifted (the 2^42-unit case).
- win-clang-cl, win-debug and linux-gcc-release (LTO) build `crd-net-tests` with no warning and pass the affected
  tags. win-clang-cl builds and replays the three fuzz targets.
- LLVM 22.1.8 tidy is clean on the eleven changed sources. The lane guards pass except `crd-check-registers` (Sudan).
  `test-repository-tools.py` fails only on the UN-embargo case.
- **No size change:** counts stay one byte and the identifiers stay 4-byte varints. The GCC rows pass unchanged. No
  per-datagram path outside the timestamp branches was touched. No pinned peer carries -04.

## Next

PATH_ACK_RECEIVE_TIMESTAMPS (section 5, 0x03178309 and 0x0317830a) is owed now that RFC 10069 multipath is in. Until it
lands, a peer that sends one on a connection that negotiated both extensions gets FRAME_ENCODING_ERROR. It needs the
codec types, a read per path and a log per path. Then section 7.3 on receive times no older than their datagram
(measured on the board), then NET-REACH: TURN over TCP and TLS listeners.
