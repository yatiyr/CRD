# 2026-12-03: NET-PATH, a canary PING for datagram-only flows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's first follow-up (the sparse fall). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2
linux-gcc-release, -debug, -public-checks); no cloud machine. **CI first:** 47053544810 (38fdab6c5) failed clang-tidy:
three function-local `constexpr` named `kX` (fc34d631, b7c10d81); lower-cased in f46a0566, pushed on its own.

## Landed

- `put_owed_ping`: a canary owed while only DATAGRAM frames too large for 1200 bytes wait (they never split) goes as a
  PING. Before, the canary's floor held every datagram back until a probe timeout fired.
- `QuicRecovery::on_timeout`: a probe timeout counts as its space's newest ack-eliciting packet, as its probes would,
  so a timer served late probes once (counting from the packet fired four more at once, 5 s late).
- `QuicConnection::on_timeout` serves every recovery timer due (`on_recovery_timeout`): two paths' timeouts that fall
  together both probe in one call (the further-path challenge case's 2 to 3).
- Tests: datagrams alone, a pause past a probe timeout, then one every 30 ms: found 219 ms after they resume, never more
  than one queued; a late timeout in the Handshake and Application spaces; the multipath and backoff cases read from
  the timeout. The recovery fuzz target requires that no space probes twice at one time.
- Teeth: without the PING, 348 ms and six datagrams held (both checks fail); without the fire-time restart, three
  recovery cases fail (the backoff, the late timeout in both spaces, the multipath count).
- Per-case probe timeouts over the 752 QUIC cases: 1,521 before, 1,506 after (the late-fire bursts gone: 0-RTT 8 to 6,
  skewed handover 179 to 166); the PMTU cases' counts and fall times unchanged.

## Measured and parked: RFC 6298's restart point

- From the earlier of the newest packet and the restart point (a send into an empty flight, an acknowledgement of an
  ack-eliciting packet), datagrams alone over the fallen path were found in 315 ms (never in 2 s now).
- It fired 125 more timeouts over the same cases (1,521 to 1,646), loss-free arms too: the receiving end's sparse
  packets, whose acknowledgements queue behind bulk data going the other way (the ACK-frequency case's 100 ms queue),
  outwait a period, and a pending timeout holds datagrams to 1200 bytes. Not landed; the Remaining item stays.

## Evidence

- crd-net-tests release 1,270 cases, 1,262 pass, 8 Windows skips; debug `[recovery]`, `[quic-pmtu]` and
  `[multipath]` 182 cases pass; `[.datagram-sweep]` 0 of 400; the 49 `crd-fuzz-net`, `crd-check` and `crd-no-`
  replays and guards pass; libFuzzer quic-recovery 74,658 runs in 241 s from the corpus into a scratch directory, no
  artifact.
- Interop (public-checks): picoquic and msquic CTests pass. ngtcp2's first run failed one of 180 cases (a client
  migration over 2% loss ended on its first socket); that case passed 24 of 24 alone and the next full run 180 of 180.
  Not seen before in the notes; the next batch reruns it once more.

## Next

1. The sparse fall without spurious timeouts: a restart point that ignores acknowledgement delay the reverse queue adds,
   measured on the same 752-case count and a healthy 30 ms datagram row with 0 and 10 ms jitter.
2. The ACK rate on the msquic board (the idle rule's 1,990 ACKs a GiB), then the client's next per-packet cost.
