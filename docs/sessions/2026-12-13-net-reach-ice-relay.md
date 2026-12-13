# 2026-12-13: NET-REACH, ICE's relayed candidates, and TickClock's re-anchoring read

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach); design: [S89](../design/network-foundation.md#ice-relay),
[DIAG.11b's TickClock](../design/runtime-diagnostics.md).

**CI.** 49041909402 (97c78b8f3): every red is the register's (S/RES/2841 is still not in ODS) or was fixed in
d956777c0. Later push runs were cancelled, so complete run 49062956894 was dispatched on 4cc4b4a49. Its reds so far
are the register's, plus linux-gcc-arm64-debug's re-anchor wait case at 238 us of 300, the lag fixed below.

**TickClock (ac8a2a67d).** 30 `[udp]` runs with kept logs all pass. One of three full `[net]` runs ended the re-anchor
wait case at 212 us of 300: after 100 ms with no read the map lagged MonotonicClock, and the wait's re-anchoring
first read returned the lagging time. That read now reads the new map, never below the old one. A calibration origin
200 us early fails the new `[tick]` case by 196 us without the fix. After it, three full runs show no early end.

## What landed (S89)

- `IceRelay`: an Allocate per host base and TURN server under the session's Ta. It reports relayed candidates and the
  mapped address (through the gatherer), falls back to a Binding on 486 or 508, and drops a relayed address equal to a
  host.
- `IcePermits`: `IceAgent` asks a relayed check's permission in its own Ta slot; a refusal fails the pair at once. An
  answer that beats its permission is held until the grant. Completion binds the channel; 3 s later the rest are
  deleted. A lost base or allocation reports Lost.
- `TurnClient` sends a Binding indication after 15 s of silence (`keepalive_ns`); S85's server takes it silently.

## Evidence

- `[ice-relay]`, 10 cases: all 16 NAT class pairs complete, via the relay exactly where no direct path exists, nothing
  unpaced; 403 fails relayed pairs within 5 s; 486 falls back; channel and deletion; keepalive 15 s holds, 0 fails;
  BaseLost; 8 lossy seeds hold answers; host-equal discard; bounds. Plus `[turn-client]`'s keepalive case.
- 17 mutations, one per rule: all fail a case.
- win-debug full `[net]`: 1258 pass, 10 skipped. linux-gcc-debug `[ice],[turn],[stun],[ice-relay],[ice-gather],[udp]`
  passes but the two namespace cases. crd-time-tests pass three times on both.
- libFuzzer, three findings in `crd-fuzz-net-ice-relay`, fixed and kept as seeds: completion before any Allocate left
  a busy loop; completion's channel permission went unreported; a base lost mid-401 sent the retry.
- After the fixes: `crd-fuzz-net-ice-relay` 249,104 executions (600 s), `crd-fuzz-net-turn-client` 186,565 (its
  oracle now admits a bare keepalive while allocated), `crd-fuzz-net-ice` 264,505; no finding.
- LLVM 22 tidy clean on the changed C++ files; Allman check passes.

## Next

The lite implementation (sections 5.2, 7.3.2, 8.2); TURN's client host on the I/O loop's sockets (a board before it
lands); then NET-REACH's Remaining in order.
