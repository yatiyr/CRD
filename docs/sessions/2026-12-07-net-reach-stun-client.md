# 2026-12-07: NET-REACH, the STUN client

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), second slice. Contract: [S80](../design/network-foundation.md#stun)
(the client, decisions 8 and 9). CI first: 47713438143 (7aa64ac21) pending, complete-tier runs 47705588896 and
47696320507 still queued in preflight; nothing to fix. RFC 8489 read again from rfc-editor.org (SHA-256 3a1c97ec...,
the same text as the first slice).

## What landed

- `StunClient` (one per server IP and port) and `StunAttempt` (one request across its transactions) in
  `crd/net/stun.hpp`. `seal` writes USERNAME or USERHASH, REALM and NONCE copied, PASSWORD-ALGORITHMS echoed with
  PASSWORD-ALGORITHM (the first of the server's list the client supports), the integrity the server answers, and
  FINGERPRINT. `on_response` judges in section 6.3's order: a long-term 401 or 438 before integrity (unknown attributes,
  the bid-down check, a 401 retried only for a new realm, a 438 only for a new nonce, at most four challenges); a
  long-term 400 without integrity as never received; integrity with the algorithm match under the key the request was
  sealed with; then unknown attributes and section 6.3.4's classes (5xx resent at most four times).
- Fixed on the way: a 128-column line in `stun_answer_binding`.

## Evidence (win-debug, WSL linux-gcc-debug and linux-clang-fuzz, this PC)

- `crd-net-tests "[stun]"`: 16 cases, 51,049 assertions, on MSVC win-debug and GCC 13 linux-gcc-debug. The five new cases script every rule's response with
  `StunWriter` (forged, unauthenticated, wrong algorithm, bid-down, stale, refused and moved realms, an RFC 5389 server,
  a 200-character realm and 700-byte nonce echoed whole, a 764-byte nonce refused, seal's refusals) and run a
  short-term round trip through `stun_answer_binding`.
- Teeth: 16 mutations, one per rule (the algorithm match, the earlier key, the 400 never-received rule, the 401
  refusal, both bid-down sites, the stale nonce, both caps, the newer-credentials retry, unknown attributes in a
  challenge, FINGERPRINT, SHA-256 after a list, the 438 to no nonce, the raw echo), each fail a case; restored, all pass.
- `crd-fuzz-net-stun` gained the client oracle: every sealed request reads back and verifies under the key its
  credentials make, verdicts move the transaction as they say, retries stop within 1 + 4 + 4 rounds, and a bid-down
  response is never taken. Four written seeds (long-term 401 and 438, short-term success, a 500); corpus 6 to 10.
  libFuzzer, `fuzz.py run --target net-stun --seconds 600`: 23,356,000 executions (38,861/s), corpus 10 to 370, 0
  artifacts. The run's binary predates two renames tidy asked for (no behaviour change); the replay passes on the
  final build.
- LLVM 22 tidy: the four changed files clean. CTest guards `crd-no-*` and `crd-check*`: 20 passed.

## Next

ICE with trickle and consent on the shared socket (demultiplexing, no grease bit), driving `StunClient` in short-term
mode; then TURN client and server on its long-term mode, and interop with coturn and libjuice.
