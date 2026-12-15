# 2026-12-15: NET-STD, receive timestamps moved to draft-ietf-quic-receive-ts-04

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Closes the item [the light review](2026-12-15-standards-register-light-review.md)
named: the pinned -03 expires on 2027-01-21, so the code and the pin move to -04 (posted 2026-11-16) together.
Design: [S73](../design/network-foundation.md#receive-timestamps).

- **CI:** nothing from this track. The new reds, win-arm64-debug in 49356378314 and in schedule run 49361704803,
  fail only on the register's Sudan entry (`crd-check-registers`, `crd-comply-sanctions-import`, and
  `crd-repository-tools`' UN-embargo case). S/RES/2841 (2026) is still the HTML shell in ODS (S/RES/2840 returns its
  PDF). I dispatched and cancelled nothing.
- **Read:** draft-ietf-quic-receive-ts-04, in full, from www.ietf.org/archive/id (29498 bytes, SHA-256
  `a57d416cbf10eb1923a0446b17459ca0c3ed542b92dd4262c2275217c56574a3`), against -03 (25604 bytes, `03387cf5…8e75`).

## What landed

- **Wire:** each Timestamp Range carries an Additional Timestamp Delta Count (deltas less one), so every range holds
  at least one delta. The reader, writer and walker changed together, and -03's empty range is now malformed.
- **Identifiers:** the transport parameters are now 0x1fed5311 and 0x1fed5312, moved through the register and
  `gen-register-ids.py`. A peer still sending -03's 0x4ac07 and 0x4ac26 negotiates nothing. Those two were the only
  read identifiers of the reserved form 31N+27, so the GREASE writer's skip loop could no longer run. A build-time
  check replaces it: `reads_no_reserved_identifier` over the single table `seen_bit` reads.
- **Errors:** a frame sent to a side that never asked is now PROTOCOL_VIOLATION (section 6; it was FRAME_ENCODING_ERROR).
  A time decoding past 2^62 - 1 us is FRAME_ENCODING_ERROR (section 6.1), checked on the frame's first time. The 2^62 ns
  bound stays the section's MAY-ignore case.
- **Plausibility (section 7.3):** the receive-time gap between two packets must not exceed the time from the earlier
  one's sending to the frame's arrival. The check is now that the latest receive time less the least one-way delay is
  at most now, allowing one unit and 1/1024 of the span. -03's spread check let a packet sent 40 ms after another be
  reported 90 ms after it.

## Evidence

- linux-gcc-debug: the whole `crd-net-tests` suite (1574 cases, 8 skipped) and the corpora of quic-codec,
  quic-recovery and quic-connection pass. The draft's section 8 examples match byte for byte.
- Seeds regenerated; the committed seeds equal the generator's. There is a new codec seed (section 8's second example,
  with ECN).
- Mutants, each caught:
  - the reader taking -03's count: the new codec seed;
  - the allowance without its unit: four section 7.3 checks;
  - the 6.1 bound unshifted: the connection's 2^42-unit case.
  - The old spread check would pass the 70 ms report, which the new bound refuses; that is derived, not run.
- win-clang-cl, win-debug and linux-gcc-release (LTO) built `crd-net-tests` with no warning and passed the affected
  tags. LLVM 22.1.8 tidy is clean on the ten changed sources (win-tidy database). The lane's `crd-check-*` and
  `crd-no-*` guards pass but `crd-check-registers`, and `check-registers --today 2026-12-16` fails only on Sudan.
- On the wire nothing changes size: a count stays one byte (at most 32 per frame), and both identifiers stay 4-byte
  varints. The simulated GCC rows (`[quic-congestion]`, `[gcc]`) pass unchanged. No per-datagram path outside the
  timestamp branches was touched, so no board was run.
- Interop: no pinned peer (ngtcp2 1.26.0, quiche, Quinn, quic-go, picoquic 2026.11.08, msquic 2.6.4) carries
  -04's identifiers (trees searched 2026-12-15).

## Next

PATH_ACK_RECEIVE_TIMESTAMPS (section 5, 0x03178309 and 0x0317830a) is owed now that RFC 10069 multipath is in. Until it
lands, timestamps ride path ID 0's ACK frames only; it needs a log and a read per path. Then NET-REACH: TURN over TCP
and TLS listeners.
