# 2026-12-03: NET-PATH, a silence past a probe timeout asks for a canary

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's second follow-up (the sparse fall). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2
linux-gcc-release, -public-checks, linux-clang-fuzz; win-debug's compile database for tidy); no cloud machine.
**CI first:** nothing to fix: 47145919752 (f46a0566) had no failed job (14 still running), 47155061433 was cancelled
and 47165194164 (bb306418) is pending.

## Landed (design S68, Black holes)

- `QuicPathMtu::on_sent(bytes, now, probe_period)`: a large packet leaving more than a probe timeout after the first
  large one that nothing acknowledged since (RFC 6298 section 5's restart point) is a silence, which asks for a canary
  as a held suspicion does. Any acknowledgement (a probe's too), a fall or a lower ceiling ends it; each canary sent
  restarts it, so it asks for one a probe timeout. Only a raised size has one. No timeout, no datagram held. The
  connection hands `QuicRecovery::probe_period_ns` through `QuicPathControl::on_sent` (one owner of the period).
  `QuicPmtuCounters::silences` counts them.
- A first version kept the canaries asked for after each three large packets for the whole silence: 32 in the SCReAM
  and GCC handover case's delay spike. One a probe timeout brings it to 6 and finds the fall as soon.
- Tests: the silence alone (start at the first unacknowledged packet, a canary each probe timeout, ended by an
  acknowledgement, a probe's, a lower ceiling and a black hole; none at the floor, unraised or without discovery);
  datagrams every 30 ms with no pause over a path fallen to 1300 bytes, found in 369 ms with no probe timeout and
  none held (a stream write every 30 ms found in 174 ms with no silence, before and after); a return path's 250 ms
  delay spike under them: two silences, nothing lost, the size kept. The PMTU fuzz target models the silence exactly.
- Found and fixed: `scripts/source-routes.json` routed `cerid_quic_peer.cpp` and `cerid_quic_board.cpp` by
  CRD_BUILD_QUIC_VS_NGTCP2 alone, though any of six peer options builds them (a tree with msquic only failed
  `crd-check-source-routes`); they are now routed by their target.

## Evidence

- Teeth: on HEAD's code the datagram case finds nothing in 2 s (0 black holes, size 1500).
- Per-case counts over all 1,273 crd-net-tests cases (temporary counters, not committed), HEAD against this change:
  probe timeouts 1,535 and 1,535, canaries 497 and 509. Cases that moved: the new ones; SCReAM/GCC handover canaries
  0 to 6; receive timestamps 12 to 11 timeouts, 1 to 2 canaries (repeatable); the 0-RTT-before-Retry case varies 6 to
  8 timeouts between runs of either binary. The ACK-frequency, storage-growth and ACK-only cases did not move.
- crd-net-tests release 1,273 cases, 1,265 pass, 8 Windows skips; `[.datagram-sweep]` 0 of 400; the
  `crd-fuzz-net`, `crd-check` and `crd-no-` CTests pass but `crd-check-isa-isolation` (below). public-checks:
  `[quic-pmtu]`, `[quic-path-control]`, `[quic-recovery]`, `[quic-datagram]` pass; ngtcp2, picoquic and msquic interop
  CTests pass. libFuzzer from the corpora into scratch directories: quic-pmtu 2,357,936 runs in 240 s,
  quic-recovery 189,929 in 150 s, quic-connection 7,558 in 200 s, no artifact. LLVM 22 tidy clean on the 9 sources.
- Not this change: `crd-check-isa-isolation` fails on `crd-crypto-board` in a tree with CRD_BUILD_CRYPTO_VS_PEERS (the
  pinned BoringSSL peer's dispatched AVX code, `crd_bssl_*` and its Keccak x4, judged as Cerid code).

## Next

1. `crd-check-isa-isolation` on `crd-crypto-board`: the BoringSSL and OpenSSL peers marked as providers.
2. ngtcp2's migration case: its base rate on main's peer against this one (full runs), traced if it recurs.
3. The bulk gap against msquic: a fresh client profile at 1 MiB windows for its next per-packet cost.
