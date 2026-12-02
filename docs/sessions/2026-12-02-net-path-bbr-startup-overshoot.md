# 2026-12-02: NET-PATH, BBR's Startup overshoot without the 128-packet cap

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows [the paced host](2026-12-02-net-path-paced-host.md), whose
commits stay unpushed. All runs were on this PC (WSL2 linux-gcc-public-checks and -release). The traces were temporary
and have been removed; the engine is unchanged. **CI first:** nothing to fix; no run on main has finished since 472bae66.

## Cause (traced, the 8 `4x1048576 ... 2.5 MB/s, 30 ms, 150 KB ... cerid bbr` rows)

- **Overflow (Cerid as the echo server):** Startup's window is 2 BDP + `extra_acked`. One run reached 306 KB, which is
  2 x 97 KB at a 3.08 MB/s sample plus 112 KB of `extra_acked`; the path holds 225 KB. One sample read 3.2 MB/s
  (259 KB over 80 ms). Both values were traced. Inferred, not traced: the ACKs queue behind the peer's data, so that
  delay reads as aggregation and compresses ACK intervals. The client rows' queue supports this: 25 to 28 ms behind a
  CUBIC echo, 7 to 9 ms behind a BBR or Reno echo. Bursts from the relay thread, which the test's comment blames, are
  not ruled out.
- **Queue (Cerid as the client):** a sample read 2.68 MB/s in Drain, so Cruise paced at 2.66 into a 2.5 MB/s link.
  The flight climbed to 2 BDP + `extra_acked` (221 KB, with `extra_acked` at 56 KB from the echo's direction).
- Cerid's BBR matches draft-07 section 5.5.9 and pinned ngtcp2's `ngtcp2_bbr.c` on both terms; this is not a
  transcription error.

## Measured: worst drop %, mean queue ms and server link use over 5 runs of the 8 rows

| Variant | Passes | Server drops | Server queue | Server use | Client queue | Client use |
|---|---|---|---|---|---|---|
| b0: draft-07 at the 65,536 default | 34/40 | up to 2.83% | up to 34.9 | 0.67-0.88 | up to 28.4 | 0.88-0.95 |
| c128: draft-07 at 128 packets (main today) | 40/40 | 0 | up to 21.0 | 0.71-0.88 | up to 19.8 | 0.86-0.95 |
| b1/t1: no `extra_acked` before full bandwidth | 80/80 | 0 | up to 8.7 | 0.53-0.67 | up to 23.3 | 0.89-0.94 |
| b2: an aggregation epoch ends after a round (quiche) | 38/40 | up to 1.01% | up to 28.7 | 0.63-0.88 | up to 30.9 | 0.88-0.95 |

Under b1 the window starts at 49.5 KB while rounds take 68 to 90 ms against a 30.8 ms minimum. Startup ends at
0.79 MB/s, and the link rate is found about 2 s later. `[bbr]` (13 cases) and the 8 `QUIC congestion*` cases pass
under b1 too (release), so only the relay rows separate the variants.

## Reference: pinned ngtcp2's BBR in the same roles (5 runs of one row added to a scratch copy of quic_interop.py, Cerid on CUBIC)

- ngtcp2 BBR as the echo server, behind Cerid's CUBIC client (1.1-1.2% drops that way): 0 to 0.73% drops,
  a 16.1 to 37.5 ms mean queue (2 of 5 runs over 30 ms) and 0.83 to 0.87 of the link.
- ngtcp2 BBR as the client: 0 drops, a 6.6 to 17.2 ms queue and 0.91 of the link.
- So the 30 ms queue bound is not BBRv3's on this two-way path. Cerid's echo-server drops (up to 2.83%) are, though:
  ngtcp2 stays under 1%.

## Decision and next

Nothing is pushed. b1 costs the echo server about 0.2 of the link against main's c128, and b2 still fails. The
"no threshold change" rule came from the previous batch's own Next, not from a user order. Next: diff Cerid's and
ngtcp2's echo-server Startup (exit round, loss response, burst) on that row to bring the drops under 1%, as ngtcp2's
are. Then base the queue check on the measured reference, and push 0e6ed6f4 with its follow-ups.
