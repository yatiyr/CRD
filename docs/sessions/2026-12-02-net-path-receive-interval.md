# 2026-12-02: NET-PATH, delivery samples spaced by the peer's receive times

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [#bbr](../design/network-foundation.md#bbr). Follows
[the ACK walk jumps](2026-12-02-net-path-ack-walk-jumps.md). All runs on this PC (WSL2 linux-gcc-debug and
linux-clang-fuzz). **CI first:** nothing to fix; 46754853982 (472bae66) still shows only win-tidy failed (fixed by
415facd0), and the runs on c12613b8 and earlier were cancelled by newer pushes; 46824516077 (b9108935) is pending.

## The fixture (bottleneck_fixture.hpp)

`Flow::set_return_queue(first, period, rise, peak)`: the far end's upload queues ahead of its ACKs, rising to `peak`
over `rise`, then draining, so every ACK that leaves during the drain arrives at once; it refuses a shape whose queue
has not drained before the next builds (ACKs keep their order). A self-test checks that the round trip rises by the
peak and one instant releases ACKs whose round trips span the fall.
On HEAD, with the 2.5 MB/s, 30 ms, 150 KB relay row and a 35 ms peak, four shapes (rise/period 25/60, 50/100,
100/700 and 300/1700 ms) read 3.08 to 3.41 MB/s, in Startup and in ProbeBW Up. Drops stay at 0.1 to 0.4%, so this
fixture reproduces the over-reading but not the relay's 2% drop bursts. A one-shot rise does not over-read
(2.500 MB/s), and neither does an instant hold.

## Landed

- `DeliveryRateSampler`: a sample's interval is the longest of the send, ACK and receive intervals. The receive
  interval is used when the peer reports receive times for both ends and they are in order. The stamp holds 1,024 ns
  ticks modulo 2^32 in its padding, so `DeliveryStamp` stays at 48 bytes (now a static_assert of its own). An idle
  restart clears the receive time. `QuicPathControl` passes the receive time, but never a handover's.
- Without receive times nothing changes, and `max_receive_timestamps_per_ack` defaults to 0 with no interop peer
  setting it: the relay rows, their 1% exit condition and `kQuicBbrSentPackets` stand exactly where they were.

## Evidence

- BBR gate (4 shapes): peak at most 1.01 times the link, drops at most 1%, goodput at least 94%. Teeth: without the
  receive interval, all four fail (3.41, 3.24, 3.24, 3.08 MB/s).
- Sampler cases: a 38 ms receive interval over a 30 ms ACK burst, on a wrapping clock and a 2^62 ns clock offset; a
  shorter receive interval, either end unreported, or a reordered one leaves the ACK interval. Path control: a
  handover's packet reads the ACK interval. Teeth: the four sampler checks, the idle-reset check and the handover
  check each fail.
- crd-net-tests, the 211 net and guard CTests (every net fuzz corpus) pass on linux-gcc-debug. libFuzzer
  `crd-fuzz-net-congestion` (the harness now passes receive times): 420 s, seed 1, scratch directory, 864,913 runs,
  clean.

## Without receive times

Two cases give the sender the same send times, ACK times and round trips for a sample. In one, a return queue
drains by as much as the forward queue fills. In the other, a faster link sits behind a steady return queue. A
sampler that reads only the sender's clock cannot tell them apart. The ngtcp2-client rows therefore need a bound on
what an over-reading does, in BBR itself.

## Next

1. A failing oracle for the relay rows' actual failure with receive times off: the fixture reproducing Startup's
   drop burst (or a window bound counting the bytes the return queue holds), before any BBR change.
2. Whether Cerid peers negotiate receive timestamps by default under BBR, with their ACK overhead measured: that
   makes this change live on the Cerid-to-Cerid rows.
