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

- **Relayed path MTU search.** A relayed path searches only when two things hold: its server took DONT-FRAGMENT, and
  the host's sockets set DF.
  - Each probe is a Send indication carrying DONT-FRAGMENT (`QuicConnection::sent_probe`, `PathRelay::probe`).
  - A probe is at most `RelayRoute::probe_bytes`, which is the queue slot less `kTurnSendIndicationBytes`.
  - A probe is never ChannelData and is never held for a permission. Data then goes as ChannelData.
- **Packet Too Big on the server's leg.** The report must come from an allocation's server and quote ChannelData of one
  of its channels or a Send indication; `turn_read_quote` reads either, cut anywhere. It goes to the relayed socket of
  the peer's family, under the report's limit less `kTurnSendIndicationBytes`, and QUIC matches the quoted packet. Any
  other report goes on as it came.
- **Fuzz targets.**
  - `crd-fuzz-net-stun` checks the quote reader against whole messages and against their cuts.
  - `crd-fuzz-net-ice-host` adds probes and Packet Too Big reports from the server and from the attacker, and a
    control bit that has A's Allocates carry DONT-FRAGMENT.
  - Its `probed` seed sends four probes and has three reports handed on as a relayed socket's.

## Evidence

- **Unit tests.** linux-gcc-debug passes `[ice-host],[ice-relay],[turn],[relayed-quic],[client-migration],[stun]`:
  135 of 137 cases. The other two are the netns cases, which need root (CI runs them).
- **Repeats.** Both DONT-FRAGMENT cases pass 15 of 15 on debug and on release.
- **Mutants.** Nine mutants each fail a case:
  - path MTU discovery off on relayed paths, or on without the host's DF;
  - no family match, a probe held for a permission, no size bound;
  - a probe sent as data, in two forms;
  - no floor under the report's limit;
  - probe room through a server that did not take DONT-FRAGMENT.
- **Fuzzing.** Both corpora replay clean. libFuzzer for 600 s each (seed 482) found nothing: `crd-fuzz-net-stun` ran
  27.7 million inputs, `crd-fuzz-net-ice-host` 6,907 (its known slow rate, a Remaining item).
- **Loopback board.** linux-gcc-release, MiB per CPU-second at both ends, best of five interleaved rounds,
  `--guarded 64 --baseline-guarded --relay-paths`, two runs. Each cell is HEAD / the other program.

| row | against e0660c18e | against a control (HEAD without the per-send `m_sent_probe` store) |
|---|---|---|
| 1 MiB, plain | 846/851, 856/869, 858/863, 858/892 | 867/870, 855/879 |
| 1 MiB, guarded, relay attached | 836/865, 843/863, 867/863, 855/882 | 861/867, 849/853 |
| fixed 64 KiB, plain / guarded | 508/515, 522/516 / 507/517, 509/515 | |

  - The 64 KiB rows are within 2% in both runs.
  - The 1 MiB rows swing by up to 3.8%. Against the control the swing is the same (−0.3% and −2.7% plain), and the
    control differs only by the one store a direct path executes. So the swing is layout plus the best round's window
    reductions (0 to 5), not the change.

## Next

CI: audit 49181019986 (macOS's move case, clang-cl, ARM64, the sanitizers) and the run for this push. Then, in order:
the S83 regression case, the ChannelBind retry's mutants, the relayed rows on the loopback board (`rebind()` per relayed
datagram), and the rest of NET-REACH's Remaining.
