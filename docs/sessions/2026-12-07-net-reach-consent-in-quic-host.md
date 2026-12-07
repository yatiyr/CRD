# 2026-12-07: NET-REACH, consent enforced in the QUIC host

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), sixth slice. Contract: [S83](../design/network-foundation.md#ice-host)
(decision 4 revised). CI: nothing to fix; 47736907729 (8eaa4aec5) pending, earlier push runs cancelled. Read: RFC 7675
sections 1, 5.1 and 5.2.

## What landed

- `PathConsent` (`io_loop.hpp`) and `QuicHost::guard_paths`: a connection whose first path an ICE pair carries is
  guarded for its life, either role; each datagram is asked about by its own path and dropped (`consent_refused`)
  where no live session consents: data, ACKs, probes, CONNECTION_CLOSE, migration and multipath probes alike.
- `IceHost` implements it from each socket's base; consent is the 5-tuple's (any live session grants, a removed one
  nothing). So a guarded connection moves only where ICE holds consent, until ICE restart lands.
- `IceAgent::carries`; `IceAgent::consent` reads only the selected pair once completed.

## Evidence (this PC: win-debug; WSL linux-gcc-debug and linux-clang-fuzz)

- win-debug: all of `crd-net-tests` (1,394 cases) pass before the follow-up; `[ice-host],[ice],[quic-client]` (81
  cases) after it; CTest `crd-no-*`, `crd-check*`: 20 pass. GCC 13: the seven ICE, STUN, loop and QUIC host tags
  pass. LLVM 22 tidy: `quic_host.cpp`, `ice_host.cpp`, `ice.cpp` clean.
- New cases: guarded and free connections to two servers (each side's lapse, the close, a new connection's Initial
  never leaving); a QUIC migration to an unconsented socket sending nothing there and finishing on the first; a
  multipath connection in turns whose second path loses consent; the real loopback ICE case with each side's session
  removed; the ICE wire stepped 1 ms through 30 s of silence to the expiry; removal refusing at once; the 403 instant.
- Teeth: 9 mutations, each failing a case (gate removed, guard asked every drain, every connection gated, guard kept
  across a reused slot, the slot's socket asked for, the host carrying or granting every carried path, consent never
  expiring once completed, the agent carrying nothing).
- `crd-fuzz-net-ice-host` gained the oracle (a host grants exactly what a live agent consents to, carries all it
  grants): 541 s of libFuzzer, 81,478 executions, no finding; 753 corpus inputs replay clean.

## Not proven here

- The loop's shared-socket branches and the per-datagram consent ask are not measured on the loopback board yet
  (Remaining since 2026-12-07). An agent never sends a 403 itself; a host revokes by removing the session.

## Next

ICE restart (guarded connections move only through it), interface monitoring, section 14.2's floor across loops
(S83.5), ICE lite, RFC 8839 candidates, libjuice interop; TURN; the loopback board row.
