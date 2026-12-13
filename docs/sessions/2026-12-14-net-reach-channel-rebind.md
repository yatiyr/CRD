# 2026-12-14: NET-REACH, a selected pair's refused ChannelBind asked again

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89 decision 6](../design/network-foundation.md#ice-relay),
[S83 decision 6](../design/network-foundation.md#ice-host). Batch 480's edits, stopped by the user on 2026-12-13 and
kept as a stash, finished here.

## CI (49142112301, 2f0b20e15)

- `crd-build-profiles` / `crd-native-build-profiles` on every lane: e38dab1e5 added `linux-clang-fuzz-search` and left
  test-native-build-profiles.py counting 30 visible presets. Fixed in 4d76fb177 (31).
- macOS: the direct-relayed-direct move case read `hosts.client.consent_refused == 1`. The client retired its
  previous generation the instant its new path validated; on the move back from the relayed pair the server's
  RFC 9000 section 9.3.3 check of the path left reaches the client a TURN hop later than the direct validation, and
  its answer on the retired pair was refused. S83 decision 6 now keeps the previous generation one validation timeout
  (`QuicConnection::validation_timeout_ns`, made public: section 8.2.4's span, which the peer's check runs by its own
  period) after the new path validated; both move cases retire by that rule and check both hosts' refusals after
  every move. The macOS mechanism was read from the code and timing, not reproduced locally: the hosted lane is its
  proof (complete run dispatched below).
- Every other red: the register's Sudan entry (resolution 2830's measures ended 2026-12-11; S/RES/2841 is still HTML
  in ODS, 2840 a PDF), `crd-check-registers`, `crd-comply-sanctions-import`, `crd-repository-tools`.

## What landed (S89 decision 6)

- `IceRelay` asks a selected pair's channel again while the pair stays selected on that allocation: 403 and 420 stand
  for the allocation; 508, a 5xx after its resends, a challenge that never passed and a bind with no free number ask
  again after section 7.4's minute. State drives it (joined, completed, the relay and epoch chosen), so a leave or a
  restart's other pair asks nothing more and two users on one pair ask once. Data goes as Send indications meanwhile.
- `AnswerForge` (turn_fixture.hpp) shared by test_turn.cpp and test_ice.cpp: forged errors in place of a success or
  before the server sees the request.

## Evidence

- linux-gcc-debug: `[ice-relay],[turn],[relayed-quic],[client-migration]` all pass (83 cases, 490,350 assertions);
  the two move cases 15 times each, 30 of 30 pass. linux-gcc-release: `[relayed-quic],[ice-relay]` 10 of 10.
  The two netns cases of `[ice-host]` need root and were not run here (CI runs them).
- Loopback board (MiB per CPU-second, both ends), HEAD against 2f0b20e15's release binary, five rounds, arm order
  reversed in the second run. Within the two-run 2% rule:

| row | run 1 head / base | run 2 head / base |
|---|---|---|
| 64 KiB, plain | 513 / 509 | 501 / 512 |
| 64 KiB, guarded | 510 / 498 | 495 / 488 |
| 1 MiB, plain | 858 / 863 | 844 / 858 |
| 1 MiB, guarded | 854 / 856 | 841 / 847 |

  These arms hold no allocation, so they measure the host and not `rebind()` itself, which runs only on a relay with
  an allocation: one flag and one comparison per relayed datagram. Relayed rows on the board stay a Remaining item.

## Next

CI: audit the complete run dispatched on this push (macOS's move case, clang-cl, ARM64, the sanitizers) and the
four open jobs of 49142112301. Then NET-REACH's Remaining in order: a Packet Too Big report on a relayed socket's
server leg matched to its connection, the relayed rows on the loopback board, path MTU probes on a relayed path.
