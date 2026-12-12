# 2026-12-12: NET-REACH, TURN's server

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 13. Contract: [S85](../design/network-foundation.md#turn).
Follows [gained addresses](2026-12-12-net-reach-gained-addresses.md).

**CI first.** Nothing from this track. In 49005625531 (f0c0842b8) every red job fails only the register tests, except
macOS's wait case (fixed in fba33a366) and win-tidy's `fuzz_host_watch.cpp` naming finding (fixed in 1f401a2bd).
49011768636 (fba33a366) and 49016902711 (2e5cc1b96) are still queued. S/RES/2841 (2026) is still not in the UN
Official Document System (its symbol returns the HTML shell; S/RES/2840 returns its PDF), so the register guard stays
red by design.

## What landed

- `reach.turn` gained RFC 8656's 26 codepoints, checked against IANA's stun-parameters.xml (SHA-256 8f64831a...,
  unchanged since S80). RFC 8656 sections 5 to 12, 14, 17 to 19 and 21.1.7 to 21.4 and RFC 8489 section 9.2 were read
  (rfc-editor.org texts, SHA-256 271f4386... and 3a1c97ec...).
- `StunLongTermServer` (stun.hpp): section 9.2.4's checks in order, a stateless nonce per source (HMAC-SHA256 of its
  expiry and the source under a drawn secret), the legacy MD5 branch answered with MESSAGE-INTEGRITY.
  `stun_reason_phrase` is now the one table of reason phrases, which STUN, ICE and TURN share.
- turn.hpp/turn.cpp: ChannelData and the typed attributes, `turn_peer_allowed`, and `TurnServer` (S85): allocations
  single and dual, retransmissions, section 7.2's checks in order, reservations, lifetimes, refreshes and deletion per
  family, permissions, Send and Data, channels both ways, ICMP, quotas per user (allocations, bytes per second),
  capacity, expiry and usage accounting. `IpPrefix` joined endpoint.hpp.

## Evidence

- `test_turn.cpp`, 14 `[turn]` cases: the long-term server's checks in order against crafted requests and its
  configuration; the wire and the peer policy; the server driven by long-term `StunClient`s through allocations,
  retransmission, 437 and 441, every Allocate check, quotas, capacity, dual stack, refresh and deletion per family,
  reservations, permissions, Send, Data, channels, ICMP, the user's rate, Binding, expiry and the usage report.
- 24 mutations, one per rule, each fail a case: retransmission, 441, the lifetime floor, the permission lifetime, a
  Send that refreshes, ChannelData without a permission, Teredo, 443, the nonce's source, its expiry, nonce before
  integrity, the user quota, ADDRESS-ERROR-CODE, the rate, channels one-to-one, reservation reuse, ICMP data, channels
  by address, relays left open, the legacy answer, DONT-FRAGMENT, the algorithm list, permission capacity, the policy
  on Send.
- The net suite passes on win-debug (every `[net]` case: 1213, 8 skipped) and whole on linux-gcc-debug (1438, 8 skipped). The
  strict local clang-tidy (LLVM 22) is clean on every new and changed file, after fixing two nested conditionals and
  two loops that are `any_of`.
- `crd-fuzz-net-turn`: three long-term clients and their model of what each was granted. Nothing reaches a peer
  without a live permission, and nothing reaches a client from an unpermitted peer or an unbound channel. A forged
  datagram draws at most 160 bytes and never a TURN success. Every answer authenticates, and every relay is closed
  once. libFuzzer ran 529 s on linux-clang-fuzz: 337,315 executions (623/s), corpus 5 to 1,187, no finding.
- No per-datagram path of the I/O loop or the QUIC host changed, so no loopback board is owed. The host slice that
  puts the server on the loop's sockets is measured there.

## Next

TURN's client, proven against this server, then the server's host on the I/O loop's sockets, then relayed candidates
in ICE; the row's Remaining lists the rest.
