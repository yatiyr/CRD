# 2026-12-15: NET-STD, PATH_ACK_RECEIVE_TIMESTAMPS on every path ID

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Closes the item [the -04 move](2026-12-15-net-std-receive-ts-04.md) named.
Design: [S73](../design/network-foundation.md#receive-timestamps). Source: draft-ietf-quic-receive-ts-04 sections 5
and 6 (the -04 move's copy, SHA-256 `a57d416c…6574a3`).

- **CI:** nothing from this track. Every newly finished red in 49345283747, 49356378314 and 49370813573 fails only on
  the Sudan entry (`check-registers` shows six FAIL lines, all on it). Nothing was dispatched or cancelled.
- **Codec:** types 0x03178309 and 0x0317830a read as `PathAck` with `ack.timestamps`. `write_quic_path_ack` writes them
  when given timestamps. Both codepoints are in the register.
- **Reporting:** each slot's recovery state holds its own `QuicReceiveRecords`. `QuicReceiveTimestampLog` keeps the
  peer's ask and one basis for the connection (section 6.1). Each slot's ACK or PATH_ACK reports its own arrivals,
  and a slot reopened for a later path ID starts with none.
  - Before: only path ID 0's ACK frames reported, and closing slot 0 ended the reports. Two recovery cases asserted
    that rule; they now assert the slot's own timestamps.
  - The first cut (064c30ecc) put four rings in every connection: 56.2 against 52.8 KiB per held connection.
    Moving the records into each slot's state cost nothing (below).
- **Reading:** a report is read against the frame's slot, so path ID 1's frame never times path ID 0's packets.
- **Errors:** a frame sent to a side that never asked is PROTOCOL_VIOLATION, with or without multipath (section 6).
  Asked for without multipath, it is FRAME_ENCODING_ERROR.

## Evidence

- linux-gcc-release: full `crd-net-tests` passes (1576 cases, 8 skipped). linux-gcc-debug passes the
  `[receive-timestamps]`, `[quic-frame]`, `[recovery]` and `[multipath]` cases. win-clang-cl and win-debug (MSVC)
  build with no warning and pass the same cases. Three corpora replay clean on Linux and clang-cl. Guards pass except
  `crd-check-registers` (Sudan). LLVM 22.1.8 tidy is clean on every changed source.
- New cases:
  - section 5's layout byte for byte, and its refusals;
  - per-slot reports on one basis, and a slot reopened on `first_path()` reporting its own packets alone;
  - slot-aware reading;
  - all four asked-and-negotiated combinations, and the count, 1-RTT, time, limit and never-opened refusals;
  - a multipath transfer under 4% loss, 3% duplication and 4 ms jitter: at least 80% of path ID 1's packets timed.
- Mutants, each caught:
  - a basis per slot: 7 checks and the recovery corpus;
  - reading on slot 0: 5 checks;
  - a reopened slot keeping its records: 2 checks and the corpus;
  - PATH_ACKs reporting nothing: 5 checks.
- libFuzzer (`-O1` search build): codec 7,974,764 runs, recovery 1,210,775 and 882,132, connection 54,167. None found
  anything. Under the keep-records mutant the recovery search failed the per-slot oracle. Its 19-byte input joins the
  corpus, with a codec seed and a connection seed for PATH_ACK_RECEIVE_TIMESTAMPS.
- Loopback board, against 262891300's `crd-quic-board`: best of 5 interleaved rounds, two runs per row (new/base).
  - Memory, KiB per held connection: 52.6/52.6 and 52.8/52.6.
  - MiB per CPU-second at 1 MiB windows: 857/881 and 836/808 (with the first cut: 840/850 and 863/864).
  - Fixed 64 KiB: 505/504 and 492/489.
  - No row loses more than 2% in both runs. On the first cut, the `crd-net-quic-board` checks passed on
    linux-gcc-public-checks.

## Next

Section 7.3's bound on receive times no older than their datagram, measured on the board. Then NET-REACH: TURN over TCP
and TLS listeners.
