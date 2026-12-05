# 2026-12-06: NET-PATH, the netem board's link splits every train

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the [random-loss note](2026-12-06-net-path-random-loss-response.md)'s
Next 2 (the 1% row). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY
DEFERS!" WSL2 linux-gcc-release, `unshare -Urn`; no cloud machine. **CI:** nothing to fix (47570884197 has no failed
job and 7 still running; 47579970242 is pending).

**Cause, traced** (an env-gated trace in `QuicHost::drain` and `SendQueue::send_through`, removed, its run not
measured): the failing run's server sent its two probe-timeout datagrams (RFC 9002 section 6.2.4, `probes = 2`),
38 bytes each, in one send; `segment_train` joined them, and the token bucket in front of netem split only trains over
its 1,984 bytes, so netem took the pair as one packet. The engine's behaviour is the RFC's and stays.

**Landed** (ee4519aa5): `quic_board.py`'s link sets lo's `gso_max_segs` to 1, so lo segments every train in software
as it leaves, and redirects lo's ingress to `ifb0`, whose root is netem. `install()` reads the setup back and refuses
lo segments above 1, no netem root on `ifb0` (one on another device does not count, a later commit) or a missing
redirect, naming a failed command; `check()` fails any drop at the ingress or the redirect (it checked the bucket's
before). `test_quic_board.py`: 26 cases pass.
- Teeth on the real board: with `gso_max_segs` left at 65535, a lossless crd-net run fails ("the server received
  5945 datagrams in 1317 messages").
- The 1% expectation, in the commit before any arm ran on the new link: the response function gives 0.82 MiB/s, the
  simulator's band 0.70 to 1.07. The traced run on the old link had printed 0.8 for crd-net; it was seen, not used.

**Board on the new link** (1 Gbit/s, 10 ms each way, limit 100,000; wall MiB/s, both ends' MiB per CPU-second;
crd-net, crd-net without offload, msquic). Every run passed the link check.
- Lossless, 5 rounds, 8 and 64 MiB: 103 and 113, 104 and 90, 113 and 118. The link did not move it: the old link
  and the new, interleaved on one binary (2 rounds each, twice), read crd-net 105, 104, 103, 102 and msquic 112, 113,
  113, 113. The [datagram loss note](2026-12-04-net-path-datagram-loss.md)'s 48 to 93 was that day's engine, not its
  link. crd-net still closes with a 78 ms smoothed RTT (an 18 MB window over a 2.5 MB path).
- 0.1%, 5 rounds: 3.1 and 65, 4.3 and 75, 1.7 and 57 (the tbf link: 2.8, 3.2, 1.7).
- 1%, 5 rounds, 4 and 32 MiB: 1.0 and 44, 0.9 and 41, **msquic 4.0** and 43. crd-net is inside the expected band
  (1.22 times the response function, 180 reductions); msquic reads 4.9 times it, above its own 1.7 at 0.1%, so the
  reading may be the two sizes' slope and not its rate (the per-round lines were filtered out of the log).
- 0.01%, 10 rounds: 47, 553 and 82 wall. A run sees about 5 losses, so the two sizes' slope stays unsettled
  (negative wait times in the no-offload arm).

## Next

1. CI: 47570884197's last jobs, then the first finished run holding d6cd33f2 onward (the asking `lowered >= 4`
   bound has no margin).
2. The 1% row's msquic at 4.9 times the response function: first whether the reading is real (per-size wall times),
   then its reductions per loss and window at close, before any crd-net change. Then a 0.01% reading that suits a
   handful of losses (the median per-run wall rate at one size, not a slope).
3. Bulk gap (its turn next): the lossless row's 78 ms standing queue on the new link; the jittered host's onset at
   0.97 ms; SCReAM's low mode; the repair row from 108 KiB; the 0.95 ms fits row's 68 drops. Then the written-ACK arm
   against the fixed bounds, with its gates and the flag deleted, and a lost-report case only the ride repairs.
   Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at padding 40, the feed-trace note's Next 2 to 4.
4. Rotation: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
