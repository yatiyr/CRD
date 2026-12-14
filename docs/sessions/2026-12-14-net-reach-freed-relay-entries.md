# 2026-12-14: NET-REACH, a closed base's relay entries freed for the next base

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89](../design/network-foundation.md#ice-relay) decision 7.
Follows the [stale 5-tuple](2026-12-14-net-reach-stale-tuple.md).

- **CI:** nothing from this track. Newly finished reds of 49272743562 (win-tidy, win-clang-cl-shipping, android, both
  linux ARM64 debug lanes, linux-gcc-arm64-asan, win-vs, win-arm64-debug) are the register's Sudan entry, or the
  win-tidy names that 7b54fd549 fixed after that run's commit (4dbd30338). 49356378314 and 49345283747 are still
  queued.
- **Defect:** `IceRelay` kept a base's entries until the relay ended. Under address churn (S84 decision 9 reclaims a
  gone socket for a gained address), the eight entries filled and every later base went unrelayed, uncounted, because
  `add_base` returned true. The same address and port back was refused as known.
- **Fix (S89 decision 7):** `IceHost` calls `IceRelay::remove_base` when the loop reports a slot Closed. The base is
  lost if it was not, then forgotten. Its entries are freed in place (client, held answer and permissions released,
  nothing sent), and every selection on them is cleared. A later base reuses a free entry once no user is owed its old
  candidates' loss; the entry keeps its epoch and server. `add_base` returns false when a server finds no entry.
- **Second defect, found by the churn case:** an allocation made anew in an entry kept the entry's preference. A
  session's agent still held that preference for the lost candidate, so it refused the new one. This also hit entries
  that expired or were lost and made again. The host now lowers a relayed candidate's preference by
  `kIceRelayedSockets` until it is free in that session.

## Evidence

- `test_ice.cpp` (new case, behind a NAT the pump now shifts ports through): removal is not undone by a restore and
  leaves no route; a leaver touches no freed client; an entry still owed a Lost event is not reused; a freed entry
  takes the next base with the same number and preference, its server-reflexive candidate told (the epoch carried
  on); a stale selection keeps no allocation at prune; a full table refuses a base; reuse works across families; the
  relay ends holding a free entry.
- `test_ice_host.cpp` (new case): nine addresses gained in turn through one slot are each relayed in one reused entry.
  The same address and port back meets 437, is deleted and is served (`relay_bases_refused` 0).
- Nine mutants each fail a case or a corpus: no removal call, no selection clear, reuse before Lost, refusal not
  reported, bases kept, preference reused, entry not freed, epoch reset on reuse, and a relay that forgets its
  allocation on restore (the restated 437 oracle below fails it). The lane was rebuilt after the restore.
- `crd-fuzz-net-ice-host`: new oracle (the relay never refuses a base) and seed `reopened-base`, which fails without
  the removal. The first search (52 executions) hit the 437 oracle on a closed socket's 5-tuple. The oracle is
  restated: the harness records each allocation by kind (A's own from a fresh Allocate, or a replay's), moves A's
  own to the excused kind only when its socket closes, erases a 5-tuple's records at a fresh success, a delete or a
  non-Allocate 437, and extends them only at a refresh. That input is adopted (`63b51cc4…`).
- `crd-fuzz-net-ice-relay`: bit 7 of the lose operation now closes the base. New oracle: a base is refused only when
  known. New seed `closed-base-added-again`, traced through 401, 437, the delete and a new allocation. The uncommitted
  `leaver-channel-no-route` seed is committed too.
- linux-gcc-debug: crd-net-tests passed 1,551 of 1,559 cases (8 skipped), and the 40 net fuzz corpora passed.
  linux-clang-fuzz-search: net-ice-relay ran 398,914 executions in 301 s and net-ice-host 7,762 in 301 s, with no
  artifact; after the restatement, 298,127 and 7,464 in 241 s, none. The `crd-check*` and `crd-no-*` guards pass but
  `crd-check-registers` (the Sudan entry). The pinned clang-tidy (LLVM 22.1.8) reads all six changed sources clean.
- No per-datagram path changed (candidate events and slot closes only), so no board run is needed.

## Next

- CI audit: 49356378314 (16aa3e1db), 49345283747 and this batch's push run, plus the open jobs of 49299042127 and
  49272743562.
- NET-REACH's Remaining items in row order: every ICMP error read from relayed sockets.
