# 2026-12-07: NET-REACH, consent enforced in the QUIC host

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), sixth slice. Contract: [S83](../design/network-foundation.md#ice-host)
(consent in the QUIC host; decision 4 revised). CI: nothing to fix; 47736907729 (8eaa4aec5) still pending, every
earlier push run cancelled (superseded). Read: RFC 7675 sections 1, 5.1 and 5.2.

## What landed

- `io_loop.hpp`: `PathConsent` (`carries`, `granted`). `quic_host.hpp`: `QuicHost::guard_paths`; a connection whose
  first path an ICE pair carries is guarded for its life, either role, and each datagram of it is written and dropped
  (`consent_refused`) on a path no live session consents to: data, ACKs, PTO probes, CONNECTION_CLOSE and migration
  probes alike. One ask per drain and path; an unguarded host asks nothing.
- `ice_host.hpp`: `IceHost` implements `PathConsent` from each socket's base. Consent is the 5-tuple's: any live
  session's agent grants it; a removed session grants nothing. Binding a connection to one session was rejected: two
  sessions between the same sockets would refuse each other's connection (S83 decision 4).
- `ice.hpp`: `IceAgent::carries`; `IceAgent::consent` reads only the selected pair once completed (O(1) per ask).

## Evidence (this PC: win-debug; WSL linux-gcc-debug and linux-clang-fuzz)

- GCC 13 linux-gcc-debug: `crd-net-tests "[ice-host],[ice],[ice-gather],[stun],[io-loop],[quic-client],[quic-server]"`,
  134 cases pass. CTest `crd-no-*`, `crd-check*`: 20 pass on win-debug (on the Linux tree 18 of 19: the runbook guard
  resolves against test executables that tree never built).
- win-debug: all of `crd-net-tests` (1,394 cases, 44.2 million assertions) pass; `[ice-host]` three times in a row.
- New cases: `test_quic_client.cpp` (guarded and free connections to two servers: the server's lapse, the client's,
  the close, a new connection on the lapsed path never sending its Initial; each connection asked once), the real
  loopback ICE case extended (each side's session removed stopping its QUIC at once, both hosts guarded);
  `test_ice_host.cpp` (two cases: granted exactly while an agent consents, stepped 1 ms through B's 30 s silence to the
  expiry, never returning; refused at once when every carrying session is removed though the agents consent);
  `test_ice.cpp` (refused at the authenticated 403's instant; `carries` on selected, unselected and unknown pairs).
- Teeth: 8 mutations, each failing a case: gate removed, guard asked every drain, every connection gated, the guard kept
  across a reused slot, the host carrying every path, the host granting what it carries, the agent's consent never
  expiring once completed, the agent carrying nothing.
- `crd-fuzz-net-ice-host` gained the oracle: each host grants a path exactly when a live session's agent consents and
  carries every path it grants. 541 s of libFuzzer
  (81,478 executions, seed 7), no finding; the corpus of 753 inputs replays clean.

## Not proven here

- The I/O loop's shared-socket branches (`deliver`, `poll`) and the host's consent ask are not yet measured on the
  loopback board against HEAD before them: a NET-REACH Remaining item since 2026-12-07.
- An agent never sends a 403 itself; a host revokes by removing the session (its requests then go unanswered).

## Next

Interface monitoring (sockets added and removed), section 14.2's floor across loops (S83.5), ICE restart and lite,
RFC 8839 candidates, libjuice interop; TURN; the loopback board row above.
