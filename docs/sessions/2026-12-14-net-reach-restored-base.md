# 2026-12-14: NET-REACH, a restored base gets its allocations back

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach).
Design: [S91](../design/network-foundation.md#ice-turn-host) decision 5.

## CI

- **win-tidy in 49220329508, this track's red, fixed in 7b54fd549:** five function-local `k` names and one `const`
  data member in three net tests. A local pinned clang-tidy now reads clean over every source changed since
  2026-12-01 (95 units).
- **Every other finished red** in 49220329508 and 49240238187 is the register's Sudan entry. S/RES/2841 (2026) is still
  in neither the UN library nor ODS.
- **Still queued:** 49272743562, 49256667001 and 49240238187. They predate the fix and will fail tidy.

## What landed

- **`TurnClient::resume`:** an allocation that is still unexpired is refreshed at once.
  - Requests that were in flight are abandoned. A permission or channel request among them is asked again as a retry.
  - Until the server answers, nothing else is asked, and `send` and `channel` carry nothing. The per-datagram receive
    path is unchanged.
  - Any answer except 437 reports it Allocated again. A 437 ends it Lost.
- **`IceRelay::restore_base`, called by `IceHost` on a restored base:**
  - While a user gathers or checks, it resumes the allocation. The relayed address is told again, and a session still
    gathering has its gathering end told again after the new candidate.
  - A 437 to the resume makes the allocation anew.
  - Any other allocation the server may hold is deleted, a 437 to that delete counting as success, then made anew.
  - An entry with no allocation is made anew.
- **`IceRelay::leave`:** a leaver's channel is unbound in any phase, so a resumed allocation refreshes no one's channel.
- **Fuzz finding, fixed:** a restored base's delete was refused by a 401, and the relay's next Allocate met 437.
  - A delete that fails (refused or unanswered) leaves the server's copy until it expires.
  - `TurnClient` now refuses an Allocate on that 5-tuple until then (`SameTuple`). After a release that met an
    Allocate's success on the wire, the wait runs to the lifetime that success granted.
  - The input is committed as `8abf0c02…`. It fails the 437 oracle without the fix.
- **Second and third fuzz findings, fixed:** a delete started from an application call named a channel socket the loop
  had not read, so the server's 64 to 79 bytes reached QUIC (the RFC 9443 oracle). The loop reads `channel_sockets()`
  only after its own calls.
  - One delete was the restore's. The other was `remove` releasing a relay whose Allocate was unanswered, which was
    already there before this batch.
  - A delete now names its socket only for an allocation that stood when it was released (`carried`). The others never
    carried a channel.
  - The inputs are committed as `1482f0e0…` and `60f59814…`. With the rule removed, the corpus fails the oracle.
- **Fourth finding: an oracle bound (80c8ba053).** Under address churn, the relay's seventh allocation stood past the
  eight relayed socket numbers that the consent and orphan oracles read. Both now read all 16. A wrap's choice of
  socket is unchanged. The input is committed as `654a189b…`.

## Evidence

- **`test_turn.cpp`, the resume case (6 sections):** held by the server; a restarted server's 437; no answer until
  expiry; a forged 441; a second absence, whose late answer goes to no one; an expired allocation, which is refused.
- **`test_ice_host.cpp`:**
  - The restore case: resumed, with no Allocate and no 437; a 437 then made anew; with no session, deleted with no
    refresh; after its lifetime, deleted then made anew.
  - An idle entry, made for a session that joined meanwhile.
- **`test_turn.cpp`, the failed-delete case:** an unanswered delete, a refused one, one met by 437 (nothing kept),
  and a release's delete of an Allocate's success.
- **Mutants:** one per rule, 19 of 19 killed.
- **win-clang-cl:** 211 of 211 `[net-reach]` cases pass.
- **linux-gcc-debug:** 211 of 217 pass; the 5 failures are the root-only cases and 1 case is skipped. The turn,
  turn-client, ice-relay and ice-host corpora replay clean on both lanes.
- **libFuzzer on linux-clang-fuzz-search (seeds 4822 to 4826):**
  - Five `crd-fuzz-net-ice-host` searches found the four findings above, and one more that is still open.
  - `turn-client` ran 296,446 executions and `ice-relay` 174,009, with no finding.
  - Open: `crash-9de5c1c0…`, parked in WSL at `~/net-reach-pending/`. A restored base's Allocate was on the wire at
    the loss, and a later fresh Allocate meets 437. The server holds an allocation its success made, an answer the
    relay took unread while the base was away (S89 decision 4). Before this batch, that base was never relayed again.
    The input is not committed, because it fails the oracle. It is a dated Remaining item.

## Next

- Read the first CI run that holds 7b54fd549, then dispatch one complete run on this head.
- Fix `crash-9de5c1c0…`, then commit it to the corpus. Add the `[.netns]` restore case with a TURN arm. Then take
  NET-REACH's Remaining items in row order.
