# 2026-12-04: NET-PATH, where the client's bulk cost against msquic lies

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (the
sender's user time per packet). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release; linux-gcc-relwithdebinfo for line attribution only, now
configured with `CRD_BUILD_QUIC_VS_MSQUIC=ON`); no cloud machine. **CI first:** nothing to fix: 47228154795 had no
failed job at the last read (its win-asan shards still running), and 47235884631 was cancelled.

## Measured (perf, user samples only: this host's perf_event_paranoid is 2)

Each board program's client sent 4 GiB at 1 MiB windows under `perf record`, about 3.0 million datagrams in 70 to 74
thousand messages. The seconds are the whole process under perf, not the board's slope. Client CPU per GiB:

| s/GiB | AEAD | copies | send loop and packet build | slot facts | pacing | other | user | system |
|-------|------|--------|----------------------------|------------|--------|-------|------|--------|
| crd-net | 0.214 | 0.052 | 0.230 | 0.044 | 0.019 | 0.108 | 0.67 | 0.25 |
| msquic | 0.194 | 0.081 | 0.064 | - | - | 0.210 | 0.55 | 0.15 |

- msquic's other holds 0.150 s of hashtable walks, mutexes, clock reads and allocation, which crd-net does not pay.
- Neither the AEAD nor the copies make the gap: crd-net encrypts at msquic's cost and copies less. The send logic does:
  0.29 against 0.06 s per GiB. System time is the other half of the client's gap (0.25 against 0.15), which no send
  logic change moves; kernel samples need root here.
- Temporary counters (not committed), 1 GiB, 751,586 datagrams, 768,734 `send()` calls: per datagram,
  `data_path` runs 13.3 times, `QuicRecovery::stopped` 12.5, `addressed` 10.5, `can_acknowledge` 7.5, `can_send` 7.4,
  `carries_data` 7.4, `amplification_credit` and `QuicPaths::credit` 6.4, `QuicCids::space` 4.1, `storage_room` 4.0,
  `has_content` 3.1, `carried_ack_ns` and `held_dark` 2.0; `has_data`, `has_frame`, the two CID scans and
  `release_ns` once. `kQuicMaxPaths` is 4: the multipath gates walk every slot for each datagram.

## Not landed (the stop rule)

- Computing those slot facts once per `send()` would remove at most their 6.6% of the client's samples (0.044 s a
  GiB, 2.7% of both ends' 1.57 s), half or less in practice, under the board's 2% gate. The gates also write state on
  each datagram (`gate_data` arms the pacer and sets the open flags, `marking()` advances ECN, `send()` chooses the
  ACK slot), so skipping them for a train's later datagrams is a redesign with its own neutrality proof.
- The copy into the packet (4.4%) is not the gap either: msquic's copies and zeroing cost more (0.081 s a GiB).

## Next

1. The per-train send: one call writes a train's datagrams against one evaluation of the window, pacer, storage and
   ACK state, each later datagram re-checking only what its own packet changed; proven by a temporary trap at every
   gate that recomputes the per-datagram answer, every release case against HEAD's binary, the grid, and the board.
2. The ACK rate (17 against 9 ACK datagrams a MiB) and the idle rule, the server's share of the gap.
