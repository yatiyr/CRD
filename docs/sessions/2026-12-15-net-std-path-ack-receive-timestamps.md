# 2026-12-15: NET-STD, PATH_ACK_RECEIVE_TIMESTAMPS on every path ID

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Closes the item [the -04 move](2026-12-15-net-std-receive-ts-04.md) named.
Design: [S73](../design/network-foundation.md#receive-timestamps). Source: draft-ietf-quic-receive-ts-04 sections 5
and 6 (the copy read for the -04 move, SHA-256 `a57d416c…6574a3`).

- **CI:** nothing from this track. Every newly finished red (49345283747's linux-arm64 ASan, linux-gcc-shipping and
  win-clang-cl-shipping; 49356378314's linux-clang-arm64-debug; 49370813573's win-arm64-debug; the repository checks)
  fails only on the Sudan entry. Nothing dispatched or cancelled.

## What landed

- **Codec:** PATH_ACK_RECEIVE_TIMESTAMPS (0x03178309, 0x0317830a with ECN counts) reads as `PathAck` with
  `ack.timestamps`, and `write_quic_path_ack` writes it when given timestamps. Both codepoints are in the register
  (`iana::unverified`).
- **Reporting:** `QuicReceiveTimestampLog` keeps a ring per path slot on one basis for the connection (section 6.1).
  Each slot's ACK or PATH_ACK frame reports its own arrivals. Closing a slot forgets what it has not reported, so a
  slot reopened for a later path ID never reports the old ID's packets. Before this, only path ID 0's ACK frames
  reported, and closing slot 0 ended the reports (two recovery cases asserted that rule and now assert the slot's own
  timestamps). The log now sits after QuicRecovery's hot fields.
- **Reading:** `QuicPeerReceiveTimes::read` and `find` take the frame's slot, so a PATH_ACK of path ID 1 times path
  ID 1's packets, never path ID 0's packets with the same numbers.
- **Errors (section 6 before RFC 10069 section 2):** a frame sent to a side that never asked is PROTOCOL_VIOLATION,
  with or without multipath. Asked for without multipath, it is FRAME_ENCODING_ERROR (no known type).

## Evidence

- linux-gcc-release: the full `crd-net-tests` passes (1576 cases, 8 skipped). linux-gcc-debug: every
  `[receive-timestamps]`, `[quic-frame]`, `[recovery]` and `[multipath]` case passes. The three corpora replay clean,
  and the CTest guards pass except `crd-check-registers` (Sudan).
- New cases: section 5's layout byte for byte with and without ECN, and its refusals. Per-slot reports on one basis,
  forgotten on close. A report timing its own slot alone. All four combinations of asked and negotiated, plus count,
  1-RTT, 2^62 - 1 us, limit and never-opened refusals. A MultipathPair under 4% loss, 3% duplication and 4 ms jitter
  times at least 80% of path ID 1's packets, with the PATH_ACKs on either path.
- Mutants, each caught: a basis per slot (7 checks and the recovery corpus), the reader on slot 0 (5 checks, the
  end-to-end case included), no forgetting on close (2 checks), and PATH_ACKs reporting none (5 checks).
- libFuzzer (linux-clang-fuzz-search): `crd-fuzz-net-quic-codec` 7,974,764 runs in 240 s and
  `crd-fuzz-net-quic-recovery` 1,210,775 in 300 s, nothing found. Under the no-forgetting mutant the recovery search
  failed the per-slot oracle. Its input, minimized to 19 bytes, is committed to the corpus and replays clean.
- **Loopback board (hot path):** `on_received` and `write_ack` now reach the log for every slot. linux-gcc-release
  ran HEAD against 262891300's `crd-quic-board`, best of 5 interleaved rounds, two runs, in MiB per CPU-second at both
  ends (new/base). 1 MiB windows: 840/850 and 863/864. Fixed 64 KiB: 509/504 and 511/510. Every row is within the
  two-run 2% rule.
- Other lanes: win-clang-cl and win-debug (MSVC) build with no warning and pass the four tags. win-clang-cl replays
  the three corpora. linux-gcc-release (LTO) builds with no warning. LLVM 22.1.8 tidy is clean on the 11 changed
  sources. clang-format leaves every added line as it is, except case labels kept in their function's style.

## Next

Section 7.3's bound on receive times no older than their datagram (the board measures it), then NET-REACH: TURN over
TCP and TLS listeners.
