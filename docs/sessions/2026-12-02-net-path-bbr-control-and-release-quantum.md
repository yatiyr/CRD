# 2026-12-02: NET-PATH, BBR's overshoot follows the ACK source, and a pacer release quantum measured

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows [the Startup overshoot](2026-12-02-net-path-bbr-startup-overshoot.md);
its commits stay unpushed. Runs on this PC (WSL2 linux-gcc-public-checks, -debug and -release); the engine is unchanged.
Operator rules applied: the 1% drop bound stays absolute; a queue reference must be ngtcp2 BBR in the same role.
**CI first:** nothing new to fix (46737169363's one failure is the cut Vulkan download e58dbfbd retries).

## BBR: echo server x client controller (4x1 MiB, 2.5 MB/s, 30 ms, 150 KB, 5 runs; server drops, mean queue, use)

| Echo server, client | Drops toward the client | Queue | Use |
|---|---|---|---|
| Cerid BBR, Cerid CUBIC | 0.33-1.37% | 11.2-28.5 ms | 0.86-0.87 |
| Cerid BBR, ngtcp2 CUBIC | 0.00-3.19% | 3.1-31.0 ms | 0.79-0.87 |
| ngtcp2 BBR, Cerid CUBIC | 0.00-0.55% | 21.5-31.5 ms | 0.84-0.88 |
| ngtcp2 BBR, ngtcp2 CUBIC | 1.18-3.08% (5 of 5 over 1%) | 11.6-13.6 ms | 0.81-0.83 |

- This corrects the previous note: pinned ngtcp2's BBR stays under 1% only behind Cerid's client. Behind its own
  client it fails the 1% bound in every run. The overshoot follows the ACK stream (the CUBIC client's data queue on
  the return path), not Cerid's sender. The queue reference with ngtcp2 on both ends is 11.6 to 13.6 ms.
- Batch 12's trace already rules out an estimator-only fix: a correct 2.5 MB/s gives 2 x 76.5 KB, plus the traced
  112 KB of `extra_acked`, which is 265 KB against the 225 KB the path holds.
- Tried: Chromium-style A0 overestimate avoidance, with A0 moved only when BBR's aggregation interval restarts.
  Behind ngtcp2 it gave 0 drops in 6 runs but 0.52 to 0.79 of the link; behind Cerid's client, 0.35 to 2.23% drops.
  Not landed. Not refuted either, since quiche's epoch threshold and per-round epoch were not checked.

## Pacer release quantum (interface version 9), measured and not landed

The rule: after a send runs the pacer's credit out, the next release waits until half the burst is back (the other
half absorbs a late wake, as Linux fq forgives one). The diff is kept outside the tree.
- Board (netem 100 Mbit/s, 20 ms, `--sent-packets 8192`, 3 interleaved rounds against HEAD): 130 against 28 MiB
  per CPU-second at an equal 10 MiB/s, with 37.7 datagrams per send message against 1.4. At 1 Gbit/s and 2 ms both
  read 157 to 158 MiB per CPU-second at 96 MiB/s.
- Simulator grid, version 8 against 9, 5 s a row: 144 rows (NewReno, CUBIC, BBR and Prague; 100 Mbit/s and 1 Gbit/s;
  1 and 20 ms; 12 KB, 64 KiB and BDP queues; exact, 250 us and 1 ms turns). 13 rows better, 21 worse, 110 the same.
  The worst are exact-timer rows on 12 KB queues: BBR at 1 Gbit/s, 20 ms 80.6 to 16.6%, at 1 ms 91.0 to 68.1%, and
  CUBIC at 100 Mbit/s, 20 ms 87.8 to 81.5%. The 1 ms-turn rows did not change.
- Not landed, under the never-regress rule. The CPU gain is real, but a fixed quantum is too bursty for a shallow
  queue on a fine host.

## Next

1. A release quantum the path teaches: start it at half the burst, cut it when packets are lost later in released
   trains (the train cap's loss attribution and hold rounds), and grow it back after clean rounds. Gate: the 144-row
   grid has no row below version 8, and the 100 Mbit/s board reads at least 130.
2. BBR stays held. Pinned ngtcp2 fails the 1% bound on the same row, so closing it needs a Startup bound that beats
   BBRv3. A cap on `extra_acked` by the return path's measured queue is the next candidate.
