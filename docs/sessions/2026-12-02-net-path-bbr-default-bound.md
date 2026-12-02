# 2026-12-02: NET-PATH, BBR's defaulted storage held at origin/main's bound so the held commits can go

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follows [the release quantum](2026-12-02-net-path-release-quantum.md).
Runs on this PC (WSL2 linux-gcc-debug, linux-gcc-public-checks; win-debug). **CI first:** nothing to fix; no run on
main has finished since 472bae66 (46737821579 still running, no failed job).

## What landed

- `QuicConnectionConfig::sent_packets` and `sent_frames` default to 0, the controller's default:
  `quic_sent_limits()` gives 65,536 packets and 524,288 frames, and BBR 128 and 1,024 (`kQuicBbrSentPackets`,
  `kQuicBbrSentFrames`), the earlier default. Explicit values are kept under every controller, each field on its own.
- The bound is temporary: it goes once Cerid's BBR drops under 1% of datagrams behind both the Cerid and the ngtcp2
  client on the 2.5 MB/s relay rows, 5 of 5 runs (header comment and NET-PATH's Remaining say so).
- `set_congestion()` reads the limits again. Under a lower ceiling a storage already grown past it takes data only
  while the entries a packet cannot reuse (`QuicRecovery::held()`: not ACK-only, not the settled head run) are
  fewer (`storage_room()`, every former `can_send_data` site); the ledger's full checks are `>=` for the same reason.
  A rising ceiling lets the storage grow again. The first push (46c51aaa) gated on all stored entries: with 1% loss
  its acknowledged and lost entries stalled the swapped connection (the lossy swap case's REQUIRE fails on it); the
  follow-up commit gates on `held()`.

## Evidence

- Pin test "QUIC BBR: a defaulted storage holds its flight to kQuicBbrSentPackets ...": the limits of every
  controller and of explicit values; BBR on a 50 Mbit/s, 50 ms path keeps its storage and flight under 136 packets
  when defaulted and passes them at 65,536; CUBIC swapped to BBR mid-transfer drains under the bound and stays under
  it, and swapped back grows past it, clean and at 1% loss (4.9 s on debug). Teeth: without the BBR default 6 checks
  fail; without the live-swap gate the flight never drains; on all stored entries the lossy case stalls.
- `--only "cerid bbr"` interop rows: 20 of 20 in each of 5 runs. All 180 `crd-net-quic-interop-ngtcp2` rows: 180 of
  180, twice.
- linux-gcc-debug: crd-net-tests 1,213 of 1,221 pass, 8 skip; CTest's 19 guards and 30 fuzz corpora pass.
  win-debug crd-net-tests 1,211 of 1,218 pass, 7 skip.
- Not fuzzed: no fuzz harness swaps a live connection's policy (`set_congestion()`), before or after this change.

## Next

1. BBR's Startup overshoot fixed in BBR (`extra_acked` bounded by the return path's measured queue), then the bound
   lifted with its pin test.
