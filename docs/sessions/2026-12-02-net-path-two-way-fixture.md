# 2026-12-02: NET-PATH, a two-way bottleneck fixture and the relay rows' ACK bursts traced

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows [packet conservation](2026-12-02-net-path-bbr-conservation.md).
All runs on this PC (WSL2 linux-gcc-public-checks); the engine is unchanged. **CI first:** nothing to fix;
46824516077 (b9108935) has 11 jobs done and none failed, and 46836688770 (33d68320) is pending.

## Landed: `Flow::set_return_link` (tests/foundation/net/bottleneck_fixture.hpp)

- Each end's ACKs go as datagrams through the reverse flow's bottleneck, behind its data: every `ack_every`th
  packet, or the first waiting one after the ACK delay (25 ms, max_ack_delay's default). One ACK acknowledges
  every packet that arrived since the last delivered ACK, in one frame. A full buffer drops the ACK; the next ACK
  covers its packets, or, when none comes, the ACK a probe timeout would elicit. An optional echo flow writes back
  each packet that arrives. The far end's events are ordered with the reverse flow's sends in `run_flows`.
- Without a return link nothing changes: all 340 `[net-path]` cases pass (8 skip), including the congestion,
  Prague, GCC, SCReAM and coupled suites.
- New case: three packets with ACKs every second packet come in two frames, the last 25 ms late. On a 50 KB/s
  return link, 399 ACKs are dropped, yet every packet is acknowledged, or lost only where the forward link dropped
  it, in frames of up to 3 packets.
- On the relay row with ACKs every second packet, a CUBIC client and BBR as the echo server, the server reads
  2.5 MB/s at most, peaks at 184.8 KB in flight and drops nothing, with receive times off and on.

## What the fixture lacks: traces of the real rows (BBR storage lifted, scratch prints, since removed)

- The server's BBR and the relay share the monotonic clock. Each ACK frame acknowledges 2944 bytes (2 datagrams
  of 1472 bytes). Between 19% and 29% of ACKs arrive within 50 us of the previous one.
- Measured on the Reno client row, in one run (the row failed the 30 ms queue check with a 34.3 ms mean and
  24 tail drops toward the client, 0.69%):
  - Burst at 249 ms: 21 ACKs within 1 ms, with the round trip falling from 82 to 58 ms. Burst at 345 ms: 23 ACKs.
  - In the relay's 10 ms bins, the client's upload is on/off. At 190-200 ms and again at 280-290 ms, only ACK-only
    datagrams enter toward the server, and the queue there falls from about 52 to 34 ms and from 50 to 39 ms.
  - Then come bursts of 58-74 datagrams per 10 ms. The first tail drop (12 datagrams) comes at 220 ms, after the
    first pause.
  - The ACKs that entered during each pause arrive together, at 249 and 345 ms.
  - Each burst raises `extra_acked`: from 15 to 60 KB, then to 94.5 KB. Startup's window reaches 300 KB, and rate
    samples read up to 3.39 MB/s.
  - The two CUBIC rows and the CUBIC row with 1% random loss show bursts of 18 at 220-250 ms in another run.
- The fixture with Cerid's own client does not reproduce this. With CUBIC and ACKs every second packet it showed
  one burst of 10 ACKs at 308 ms; the other client variants were not checked for bursts. The variants were CUBIC or
  NewReno, paced or not, and with or without HyStart++. In all of them the server's Startup ends near 360 ms at
  0.98 MB/s, so the fixture cannot fail on HEAD.

## Next

1. Drive the fixture's reverse traffic from a failing row's recorded upload, as a pinned test input: the
   relay's entry times and sizes of the data datagrams toward the server, 1472 bytes each. The fixture makes the
   ACKs itself. The test then fails on HEAD by Startup's peak flight against 225 KB, with receive times off.
   The replay is open loop, so the real rows stay the oracle for the fix. Add a case where every ACK is dropped,
   to exercise the probe-timeout cover.
2. Bound what bursty ACK aggregation adds in Startup, held to the real rows (5 of 5 behind both clients).
