# 2026-12-03: NET-PATH, a black hole needs six large losses

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's first follow-up (the datagram check it widened).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (WSL2 linux-gcc-debug and -release); no cloud machine. **CI first:** nothing to fix: 47025202916 has no failed
job, and the runs for 065400161 and ea8a72064 were cancelled before any job ran.

## Cause (temporary per-endpoint traces, not committed)

- The hostile datagram case runs at 10% loss and 5% duplication (`Path::loss` and `duplicate` are per mille; the last
  note's 1% and 50% were misread). On seed 6 one end sent only three 1472-byte packets in 60 ms (pn 177, 181 and 186,
  the datagrams between them small). All three were dropped, never acknowledged, each declared lost alone 80 ms after
  it left: three suspect detections spanning 61 ms against a 41 ms round trip, so the search fell to 1200 bytes and 3
  queued datagrams no longer fit. The detector worked as specified; its evidence was too thin for sparse large packets.
- A hidden sweep of the case over 400 seeds (`crd-net-tests "[.datagram-sweep]"`, 2 s in release) fell in 15.

## Landed (design S68, Black holes)

- `kQuicPmtuBlackHoleLosses = 6`: the held suspect detections must also have lost six large packets together (each
  detection's count kept beside its time and size, a replaced newest adding its count). Three in a row are random
  loss's evidence once in a thousand at 10%, six once in a million; a fall loses whole flights in one detection, so
  the fall cases keep their bounds. Confirmation probes were weighed and not taken: the recovery-period gate holds them back
  exactly while losses are being declared, and each would add a round trip to every fall.
- `DatagramFlow::check` is exact again: no black hole, and `sent == kCount`.
- Tests: a new unit case of sparse single losses (five held are none, the sixth a black hole, an acknowledgement as
  large clears the five); the unit cases that fell on three single-packet detections now lose two a detection, and
  the congested one checks that five losses are none before the sixth falls.
- Teeth: `kQuicPmtuBlackHoleLosses = 1` (the old rule) fails the new case (3), the hostile case (4: seed 6, both
  versions) and the sweep (20 checks over 15 seeds).
- Sweep 0 of 400. `[quic-pmtu]` 31 cases pass in release with the fall bounds unchanged (110 ms mid-transfer, the
  two-way fall, 250 ms before a flight). crd-net-tests debug 1,267 cases, 1,259 pass, 8 Windows skips; the 49
  `crd-fuzz-net`, `crd-check` and `crd-no-` replays and guards pass; libFuzzer quic-pmtu 2,566,079 runs in 241 s
  from the corpus into a scratch directory, no artifact; the ngtcp2 interop CTest (its falling relays) passes.

## Next

1. The ACK rate's next cause on the msquic board: the idle rule (`idle_ns` at the smoothed RTT) sent 1,990 of 9,215
   ACKs a GiB on the loopback in the last batch's stand-in count; then the client's next per-packet cost.
