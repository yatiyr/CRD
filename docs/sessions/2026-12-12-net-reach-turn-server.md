# 2026-12-12: NET-REACH, TURN's server

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 13. Contract: [S85](../design/network-foundation.md#turn).
Follows [gained addresses](2026-12-12-net-reach-gained-addresses.md).

**CI first.** Nothing from this track. In 49005625531 (f0c0842b8) every red job fails only the register tests, apart
from macOS's wait case (fixed in fba33a366) and win-tidy's `fuzz_host_watch.cpp` finding (fixed in 1f401a2bd).
49011768636 and 49016902711 are still queued. S/RES/2841 (2026) is still not in the UN document system, so the
register guard stays red by design (locally too: only its Sudan lines fail).

## What landed

- `reach.turn`: RFC 8656's 26 codepoints, checked against IANA's stun-parameters.xml (unchanged since S80).
- `StunLongTermServer`: RFC 8489 section 9.2.4 in order, with a stateless per-source nonce. `stun_reason_phrase` is
  now the one reason table.
- turn.hpp/turn.cpp: ChannelData, the typed attributes, `turn_peer_allowed` and `TurnServer` (S85, decisions 1 to 9).
  Review fixes, before the push:
  - an expired allocation is reaped before any request reads it;
  - Teredo and 6to4 clients are refused;
  - unauthenticated answers carry no SOFTWARE.

## Evidence

- 16 `[turn]` cases. 27 mutations, one per rule, each fail a case.
- Net suites pass on final code: win-debug's every `[net]` case (1215, 8 skipped); linux-gcc-debug whole, 1438 cases
  before the review fixes, with `[turn]`, `[stun]` and ICE again after them. linux-clang-tsan runs `[turn]` and
  `[stun]`. The linux-gcc-debug guards pass, apart from the known register failure (include budget, register-ids
  drift, both corpora). Strict clang-tidy (LLVM 22) is clean on every changed file.
- `crd-fuzz-net-turn` runs three long-term clients against their model of what each was granted. Its oracles:
  - nothing is relayed without a live permission;
  - nothing is delivered from an unpermitted peer or on an unbound channel;
  - a forged datagram draws at most 128 bytes and never a TURN success;
  - every answer authenticates, and every relay closes once.
  libFuzzer on linux-clang-fuzz for 529 s: 315,159 executions (582/s), corpus 5 to 1,217, no finding
  (an earlier run, before the review fixes, made 337,315, also with no finding).
- No per-datagram path of the loop or the QUIC host changed, so no board run was needed.

## Next

TURN's client against this server; then the server's host on the loop's sockets (board owed); then relayed candidates.
