# 2026-12-14: NET-REACH, path MTU on a relayed path and Packet Too Big on the server's leg

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic) decision
2 and its Packet Too Big bullet. Finishes batch 481's edits, which the app restart left in a stash.

## CI (49142112301 and 49142019385, 2f0b20e15)

Every red is the register's Sudan entry (S/RES/2841 still unpublished), `crd-build-profiles` (fixed in 4d76fb177) or
TP-5, with two exceptions:
- macOS's move case, on a commit before a97505578. Its proof run, 49181019986, is still queued.
- A TSan SEGV in `crd-hesap-tensor-permute-kernels-at-sse2` (job 151200083632). It is not in network code.

## What landed

- **Relayed path MTU search**, only through a server that took DONT-FRAGMENT and from sockets that set DF: each probe
  is a Send indication carrying it (`QuicConnection::sent_probe`, `PathRelay::probe`), at most
  `RelayRoute::probe_bytes`, never ChannelData and never held for a permission.
- **Packet Too Big on the server's leg**: a report from an allocation's server quoting ChannelData of its channel or a
  Send indication (`turn_read_quote`, cut anywhere) goes to the relayed socket of the peer's family, its limit less
  `kTurnSendIndicationBytes`, for QUIC to match. Any other report goes on as it came.
- **Fuzzing**: `crd-fuzz-net-stun` checks the quote reader on whole and cut messages; `crd-fuzz-net-ice-host` adds
  probes, server and attacker reports and DONT-FRAGMENT allocations (its `probed` seed: four probes sent, three
  reports handed on).

## Evidence

- linux-gcc-debug: `[ice-host],[ice-relay],[turn],[relayed-quic],[client-migration],[stun]` pass 135 of 137 (the two
  netns cases need root; CI runs them); the CTest guards pass but the register's Sudan entry. Both DONT-FRAGMENT cases
  pass 15 of 15 on debug and release.
- Nine mutants each fail a case: discovery off on relayed paths or on without the host's DF, no family match, a probe
  held for a permission, no size bound, a probe sent as data (two forms), no floor under the report's limit, probe room
  through a server that did not take DONT-FRAGMENT.
- Both corpora replay clean. libFuzzer for 600 s each (seed 482) found nothing: `crd-fuzz-net-stun` ran
  27.7 million inputs, `crd-fuzz-net-ice-host` 6,907 (its known slow rate, a Remaining item).
- **Loopback board.** linux-gcc-release, MiB per CPU-second at both ends, best of five interleaved rounds,
  `--guarded 64 --baseline-guarded --relay-paths`, two runs with the programs swapped. Cells are HEAD / e0660c18e.
  - First build: the 1 MiB guarded row cost 3.4% and 2.3%. An A/A run of e0660c18e against itself read within 0.1% on
    that row, so the cost was real. GCC had inlined `report_too_big` into `IoLoop::deliver`, and `deliver` then left
    the receive loop as a call per datagram (`nm`: an out-of-line `deliver`).
  - Fix: `report_too_big` is `CRD_NOINLINE`. `deliver` is inlined again, and every row is within 2% in both runs:

| row | run 1 | run 2 (swapped) |
|---|---|---|
| 1 MiB, plain | 843 / 851 | 857 / 857 |
| 1 MiB, guarded, relay attached | 840 / 845 | 851 / 861 |
| fixed 64 KiB, plain | 504 / 501 | 504 / 506 |
| fixed 64 KiB, guarded, relay attached | 494 / 499 | 492 / 499 |

## Next

CI: audit 49181019986 (macOS's move case, clang-cl, ARM64, the sanitizers) and the run for this push. Then, in order:
the S83 regression case, the ChannelBind retry's mutants, the relayed rows on the loopback board (`rebind()` per relayed
datagram), and the rest of NET-REACH's Remaining.
