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

- `kQuicPmtuBlackHoleLosses = 6` (791e4508): the held suspect detections must also have lost six large packets
  together, each detection's count kept beside its time and size. Three in a row are random loss's evidence once in
  a thousand at 10%, six once in a million; a fall under bulk data loses whole flights in one detection. Confirmation
  probes were weighed and not taken: the recovery-period gate holds them back exactly while losses are declared.
- A fourth suspicion joins the newest held one (second commit): it keeps the older send time and the smaller size, so
  a late acknowledgement of the older losses clears both. Replacing it kept the older count after its packet arrived.
- `DatagramFlow::check` is exact again: no black hole, and `sent == kCount`.
- Tests: sparse single losses (five held are none, the sixth falls, an acknowledgement as large clears the five); a
  late acknowledgement of a joined detection's packet (six fresh losses needed after it); the unit cases that fell on
  three single-packet detections now lose two a detection, and the congested one checks five before the sixth.
- Teeth: `kQuicPmtuBlackHoleLosses = 1` (the old rule) fails the sparse case (3), the hostile case (4: seed 6, both
  versions) and the sweep (20 checks over 15 seeds); replacing instead of joining fails the late-acknowledgement
  case (3).
- Sweep 0 of 400. Fall times read through the bounds, identical under both rules: mid-transfer 101.1 ms (CUBIC and
  NewReno), the two-way fall 97.4 ms, before a flight 240.0 ms. crd-net-tests release 1,268 cases, 1,260 pass, 8
  Windows skips (debug before the join: 1,267, 1,259); the 49 `crd-fuzz-net`, `crd-check` and `crd-no-` replays and
  guards pass; libFuzzer quic-pmtu 2,566,079 runs in 241 s from the corpus into a scratch directory, no artifact;
  the ngtcp2 interop CTest (its falling relays) passes.
- Found, not fixed: large datagrams every 30 ms and nothing else over a path fallen to 1300 bytes are never declared
  lost in 2 s (old rule too): each one re-arms the probe timeout (RFC 9002 section 6.2.1, from the newest
  ack-eliciting packet; about 70 ms on the 40 ms path) before it fires, and no acknowledgement comes back.

## Next

1. The sparse fall: a flow whose ack-eliciting packets all vanish must probe within a PTO of its oldest one (the
   parked case: datagrams of the largest payload every 30 ms, the path falling to 1300 bytes), then a bound on it.
2. The ACK rate's next cause on the msquic board: the idle rule (`idle_ns` at the smoothed RTT) sent 1,990 of 9,215
   ACKs a GiB on the loopback in the last batch's stand-in count; then the client's next per-packet cost.
