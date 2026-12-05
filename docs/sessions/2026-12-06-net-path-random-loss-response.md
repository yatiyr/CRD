# 2026-12-06: NET-PATH, the loss response on a path that drops single datagrams

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation slot's other item (the
[fits note](2026-12-06-net-path-fits-phase-mean.md)'s Next 2; first board in the
[datagram loss note](2026-12-04-net-path-datagram-loss.md)). User decision on record (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on WSL2 linux-gcc-release and debug at 08aae8bb, with
`unshare -Urn` for the board. LLVM 22 tidy is clean and the 19 CTest guards pass. No cloud machine was used and no engine
code changed. **CI:** nothing to fix (47570884197 has no failed job; 47576665790 is pending).

**Landed.** A simulator case holds NewReno and CUBIC to the AIMD response function on a 20 ms path with random loss and
no queue: 0.1, 0.2, 0.5 and 1% loss, two loss patterns, 300 loss events a run.
- Rate: 0.85 to 1.3 times sqrt(3 / (2p)) datagrams a round trip. The bounds come from the mechanism, with HEAD's spread
  inside them (no candidate arm). Beta 7/10 with alpha 1 would read 1.37.
- Reductions: exactly one for each loss of a packet sent after the last reduction began, and some losses fall inside
  a period. The fixture counts these itself (`fresh_losses`), and `set_seed` picks the loss pattern.
- HEAD over ten patterns: NewReno 0.946 to 1.084, CUBIC 1.039 to 1.177 (its alpha is 1 past its prior window).
- Teeth, each restored and rebuilt:
  - CUBIC on its curve alone reads 0.19 to 0.22 and fails all 8 CUBIC runs.
  - NewReno with beta 7/10 reads up to 1.39 and fails 7 of 8.
  - A reduction inside a recovery period fails the count in all 16 runs.
- Run time: 0.17 s on release, 0.69 s on debug. The six controller tags pass on both (1,691,361 assertions).

**Board** (1 Gbit/s, 10 ms each way, netem limit 100,000, 5 rounds, slope 8 to 64 MiB; wall MiB/s, MiB per CPU-second):
- 0.1%: crd-net 2.8 and 61, without offload 3.2 and 64, msquic 1.7 and 47. The response function at 1,425 payload
  bytes and 20.2 ms is 2.6 MiB/s: crd-net reads 1.08 of it (the simulator's CUBIC band), msquic 0.65. crd-net closed
  with 45 reductions; about 47 client datagrams are expected lost.
- 0.01%: two boards disagree. crd-net read 19 and 61, without offload 72 and 101, msquic 108 and 38. A run sees about
  5 losses, so 5 rounds do not settle it. This host's tc has no netem `seed`.
- 1%: not valid yet. The link check failed in crd-net's first run ("the client received 1029 datagrams in 1028
  messages"): one server train fit the 1,984-byte tbf bucket and crossed whole. The train is not yet identified.
  This host has no tcpdump, and CAKE is unknown to its kernel.

## Next

1. CI: 47570884197's last jobs, 47576665790 (2971d279), then the first run holding this batch's commits.
2. The 1% row: identify the server's train first (two ACK-only datagrams in one send would be an engine matter).
   Then a link that splits every train, then the row. The 0.01% row needs more rounds.
3. Bulk gap (the next pair): the jittered host's onset at 0.97 ms; SCReAM's low mode; why the repair row lowers
   nothing from 108 KiB; the 0.95 ms fits row's 68 drops. Then the written-ACK arm against the fixed bounds, with its
   gates; a lost-report case only the ride repairs. Carried: HEAD's 787 ACKs, the 4 ms lost dip, `immediates` at
   padding 40, the feed-trace note's Next 2 to 4.
4. Rotation, after this item: ACK_FREQUENCY's items, BBR (one in three), the Windows and macOS waits, the coarse share.
