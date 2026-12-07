# 2026-12-07: NET-REACH, the ICE agent

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), third slice. Contract: [S81](../design/network-foundation.md#ice).
CI first: 47717513113 (2437f4d14) pending; complete-tier runs 47705588896 and 47696320507 still queued; nothing to fix.
Read from rfc-editor.org for what this slice implements: RFC 8445 sections 5.1.1.3 to 5.1.3, 6 to 12, 14 and 19.5.1
(SHA-256 60bb913e...), RFC 8838 sections 7 to 15 (3e6a19dd...), RFC 7675 section 5 (301ef56c...), RFC 9443 section 3
(fa426484...); the ICE and consent codepoints checked against IANA's stun-parameters.xml (8f64831a..., the
file the STUN slice read) through register-review.py's reader.

## What landed

- `crd/net/ice.hpp`: `IceAgent` (candidates, foundations, pairs with RFC 8838's trickle rules, Ta-paced and triggered
  checks, peer-reflexive learning on both sides, role conflicts, regular nomination, completion, failure with
  end-of-candidates, RFC 7675 consent), `ice_priority`, `ice_pair_priority` and RFC 9443's `ice_demultiplex`.
- STUN for ICE: `StunTransaction::cancel` (RFC 8445 7.3.1.4 and 8.1.2), the Binding server split into
  `stun_judge_binding` and `stun_write_binding_answer` so a usage's error (487) is answered with the request's
  integrity, `StunClient::reset`, reason phrases for 403 and 487.
- Register: `reach.ice` gains PRIORITY, USE-CANDIDATE, ICE-CONTROLLED, ICE-CONTROLLING and 487; new `reach.ice-consent`
  (RFC 7675, 403).

## Evidence (this PC: win-debug, WSL linux-gcc-debug and linux-clang-fuzz)

- `crd-net-tests "[ice],[stun]"`: 39 cases, 63,937 assertions, on MSVC win-debug and GCC 13 linux-gcc-debug. The 21
  `[ice]` cases run two agents over a simulated wire with NATs of RFC 4787's classes: all 16 pairs of full cone,
  address restricted, port restricted and symmetric complete or fail NoPath exactly where no path exists without a
  relay; 32 seeds of 10% loss, 10% duplication and 40 ms reordering jitter all complete; consent holds 2 minutes at 4 to
  6 s and lapses within 30 s of silence; plus the scripted peers of S81's proof list.
- Teeth: 36 mutations, one per rule of S81 and of the STUN changes (checks, answers, requests, roles, nomination,
  pairing, limits, consent, cancellation), each failing a case; restored, all pass.
- Found on the way: `consent()` allowed any valid pair after selection; RFC 8445 section 12.1 allows only the selected
  one (fixed, tested).
- `crd-fuzz-net-ice` (new, four written seeds): libFuzzer `fuzz.py run --target net-ice --seconds 600`, 455,492
  executions, corpus 4 to 1,300, 0 artifacts. Its first start found a harness fault (a `memcpy` from an empty reply's
  null pointer, UBSan), fixed before the run. The run's binary predates the section 12.1 fix and a pairing refactor;
  its 1,304 inputs replay clean on the final GCC build.
- LLVM 22 tidy: the changed sources clean. CTest guards `crd-no-*` and `crd-check*`: 20 passed.

## Next

ICE on real sockets: gathering (interfaces with RFC 8421 preferences, server-reflexive from `StunClient` and QUIC
address discovery), the agent beside QUIC in the I/O loop, ICE restart and lite, RFC 8839 candidates, then interop with
libjuice; TURN after.
