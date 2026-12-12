# 2026-12-13: NET-REACH, TURN's client

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 14. Contract: [S86](../design/network-foundation.md#turn-client).
Follows [TURN's server](2026-12-12-net-reach-turn-server.md).

**CI first.** Nothing from this track. In 49005625531 (f0c0842b8) every red job fails only the register tests
(`crd-check-registers`, `crd-comply-sanctions-import`, `crd-repository-tools`); its macOS wait case and win-tidy's
`fuzz_host_watch.cpp` finding were fixed in fba33a366 and 1f401a2bd. 49025058085 (f294f79c7) is pending and
49011768636 queued. S/RES/2841 (2026) is still in neither the UN Digital Library nor ODS: the same queries find
S/RES/2840 (records 4135476 and 4135477, a PDF from ODS), so the register guard stays red by design.

## What landed

- `TurnClient` (turn.hpp, turn_client.cpp): one allocation on one server over one 5-tuple, sans I/O. The Allocate
  with section 7.3's checks and section 7.4's waits, refreshes, permissions and channels kept while wanted, one
  family released, Send and ChannelData out, Data indications and ChannelData in (S86, decisions 1 to 5).
- `StunClientConfig::sha256_first`: SHA-256 whenever the server offers it beside MD5 (RFC 8656 section 6).
- `crd-fuzz-net-turn-client`, registered in the fuzz driver and its repository test, with four seeds.

## Evidence

- 11 `[turn-client]` cases against S85's server over a queued wire (listed in S86's proof). The hostile-wire case
  runs two hours on four seeds of 20% loss, 10% duplication and 60 ms of jitter, and loses nothing for good.
- 27 mutations, one per rule, each fail a case (SHA-256 order, a retransmission sealed anew, 508 resent, lifetimes from the last send, no refresh
  lead, data from any peer, ChannelData on any number, no quiet time, permissions not kept, 437's 5-tuple, 486, 440,
  420, the mapped family, 437 to a refresh, a ChannelBind's 400, the family a refresh names, Send unpermitted, DF
  over ChannelData, any source, no expiry, 508 per family, an unanswered refresh, the blocking codes, a family's
  peers on release, ICMP, the token).
- win-debug: every `[net]` case passes (1233, 8 skipped), the new corpus replays.
- linux-gcc-debug: `[turn]`, `[stun]` and every ICE suite pass (126 cases), the `[.netns]` cases under
  `unshare -rn` (17), both TURN corpus CTests; linux-clang-tsan: `[turn]` and `[stun]` (44 cases).
- linux-gcc-debug guards (`crd-check*`, `crd-no-*`, every `crd-fuzz-net-*` corpus): 56 of 57 pass; the one red is
  `crd-check-registers`, only its Sudan lines (above).
- `crd-fuzz-net-turn-client` on linux-clang-fuzz for 488 s: 282,000 executions (562/s), corpus 4 to 1,432, no
  finding. Its oracles have teeth: with the Data indication's permission check removed it fails in 13 executions,
  and with 508 resent in 4.
- Strict clang-tidy (LLVM 22) is clean on every changed C++ file. No per-datagram path of the loop or the QUIC host
  changed, so no board run was owed.

## Next

TURN's server and client hosts on the I/O loop's sockets (the server's board owed), then relayed candidates from
`TurnClient` into ICE.
