# 2026-12-14: NET-REACH, a restored base gets its allocations back

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach).
Design: [S91](../design/network-foundation.md#ice-turn-host) decision 5.

## CI

- **win-tidy (49220329508), fixed in 7b54fd549:** this track's red. Five function-local `k` names and one `const`
  member in three net tests broke the naming rule. A local pinned clang-tidy now reads clean over every source changed
  since 2026-12-01, and over this batch's.
- **Other reds:** every other finished red in 49220329508 and 49240238187 is the register's Sudan entry. S/RES/2841
  (2026) is still in neither the UN library nor ODS.
- **Still queued:** 49272743562, 49256667001 and 49240238187.
- **Dispatched:** one complete run on this batch's last commit (its ID is in the batch summary).

## What landed

- **`TurnClient::resume`:** refreshes an unexpired allocation at once.
  - It abandons the requests in flight. A permission or channel request among them is asked again as a retry.
  - Until the server answers, it asks nothing else and carries nothing.
  - A success, a 441 or a 443 reports it Allocated again. Section 5 answers 441 and 443 only for an allocation it
    holds.
  - A 437 ends it Lost.
  - If the refresh goes unanswered through its transaction, or is refused before the server looks up the 5-tuple, the
    allocation ends. The 5-tuple then takes no Allocate before the allocation would have expired.
- **`IceRelay::restore_base`, called by `IceHost`:**
  - While a user gathers or checks, it resumes. The relayed address is told again, and gathering's end is told again
    after it.
  - After a 437, it is made anew.
  - Anything else the server may hold is deleted, a 437 to the delete counting as success, then made anew.
  - An entry with no allocation is made anew.
  - `leave` unbinds a leaver's channel in any phase.
- **Fuzz findings, fixed:**
  - A delete that fails keeps its 5-tuple from an Allocate until the allocation expires. Found as a 437 after a
    refused delete; input `8abf0c02…`.
  - A delete names its socket a channel socket only for an allocation that stood when released. Otherwise an
    application call named a socket the loop had not read; one cause was there before this batch. Inputs `1482f0e0…`
    and `60f59814…`.
  - The consent and orphan oracles read all 16 relayed sockets, not 8. Input `654a189b…`.

## Evidence

- **Tests:**
  - `test_turn.cpp`: the resume case (7 sections) and the failed-delete case (4).
  - `test_ice_host.cpp`: the restore case (5 sections) and an idle entry.
- **Mutants:** 22, one per rule, all killed. Each committed input fails its oracle without its fix.
- **win-clang-cl:** 212 of 212 `[net-reach]` cases pass.
- **linux-gcc-debug:** 212 of 218 pass. The 5 failures are the root-only cases, and 1 case is skipped. The turn,
  turn-client, ice-relay and ice-host corpora replay clean on both lanes.
- **libFuzzer on linux-clang-fuzz-search:**
  - `turn-client` ran 296,446 executions and `ice-relay` 174,009, with no finding.
  - Every one of the five `ice-host` searches (seeds 4822 to 4826) ended in a finding: the four above, then
    `crash-9de5c1c0…`, which is still open.
  - In that input, an Allocate was on the wire when its base was lost. The relay took its success unread (S89 decision
    4), so a fresh Allocate after the restore meets 437. Before this batch, that base was never relayed again.
  - The input is parked in WSL at `~/net-reach-pending/`, not committed. It is a Remaining item.

## Next

- Fix `crash-9de5c1c0…`, commit it to the corpus, and search again until a search ends clean.
- Audit the dispatched complete run and the three queued runs, including macOS's first-refusal line.
- The `[.netns]` restore case with a TURN arm. Then NET-REACH's Remaining items, in row order.
