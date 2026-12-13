# 2026-12-13: NET-REACH, TURN retries paced by Ta and the host's floor

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89 decision 5](../design/network-foundation.md#ice-relay).

## CI

- 49062956894 (4cc4b4a49), finished jobs: every red is the register's (Sudan: S/RES/2841 is still not in ODS) or
  `crd-comply-sanctions-import` on the same entry. The exception is linux-gcc-arm64-debug's wait case at 238 us of
  300, the symptom ac8a2a67d fixed after that commit. 24 jobs still run; push run 49069356196 is pending.

## What landed

- Section 5.1.1.2 makes a retry after a recoverable error a new Ta transaction, and section 14.2's 5 ms floor binds
  every transaction. Before this, `TurnClient` sent its retries (401, 438, 5xx, 420) at once, and `IceRelay`'s
  deletes and completion's ChannelBind could leave together.
- `TurnClientOutput::pace` and `pace_at_ns`: every new transaction asks first, a retry (an error answer or no answer)
  as `Retry`, anything else as `New`. A refused one waits in its slot, unsent and matching no answer. The default lets
  each go at once, so a client outside ICE is unchanged.
- `IceRelay`: `Retry` from the session's Ta and the floor, `New` from the floor alone. A request whose slot the caller
  claimed (a first Allocate, a permission in `IceAgent`'s check slot) uses that claim, so no slot carries two.
- A release while the challenged Allocate waits deletes nothing: the server holds no allocation.
- Test fix: the stale-nonce cases ran at 3601 s, but S85's nonce lives 600 s and the 3240 s refresh had renewed it, so
  no 438 came. They now run at 700 s and count both retries.

## Evidence

- `[turn-client]` pacing case: a challenge's (401 duplicated), stale nonce's, forged 500's, 420's and unanswered
  permission's and refresh's retries each go one Ta (50 ms) later; refreshes go on the floor, requests asked together
  5 ms apart; a release while the challenged Allocate waits sends nothing.
- `[ice-relay]` counts every TURN request against Ta (before: first Allocates and permissions). All 16 NAT pairs are
  unpaced 0. A new case with two allocations and a host floor keeps every request of both sides 5 ms apart, through
  completion, the 3 s delete and the release. A lost CreatePermission success makes the held answer deterministic (it
  was counted by chance across the lossy seeds, which now check Ta under loss).
- Mutations, each failing: relay pace off (HEAD's behaviour) 5 cases; launch ignoring the pace 6; Retry on the floor
  5 plus the fuzz Ta oracle; `New` not on the floor 1 plus the fuzz floor oracle; an always-deleting release 1; an
  unanswered permission as New 1; held slots matching answers, the fuzz named-peer oracle; a paid slot carrying two
  requests, the fuzz floor oracle (its seed, `permission-slot-carries-one`, added for it).
- win-debug full `[net]`: 1262 pass, 10 skipped. linux-gcc-debug `[turn],[turn-client],[ice],[ice-relay],[stun],
  [ice-gather]` passes but the two namespace cases (root). linux-gcc-release (LTO) builds them with no warning.
- libFuzzer 600 s, no finding: `crd-fuzz-net-ice-relay` 259,825 executions (oracles: the floor, Allocates a Ta apart,
  each transaction paid by a claim); `crd-fuzz-net-turn-client` 348,847 (each transaction on a grant; a permission or
  channel believed only for a peer a request named). New seeds: paced variants, a held retry on a lost base, a forged
  answer to a held request.
- LLVM 22 tidy clean on the six changed C++ files; Allman check passes. `crd-fuzz-net-turn` and
  `crd-fuzz-net-turn-client` now have their rows in [test instruments](../design/test-instruments.md).

## Next

CI: the rest of 49062956894 and a complete run on this push (hosted proof of ac8a2a67d). Then the lite
implementation (sections 5.2, 7.3.2, 8.2), TURN's client host on the I/O loop's sockets, and the rest in order.
