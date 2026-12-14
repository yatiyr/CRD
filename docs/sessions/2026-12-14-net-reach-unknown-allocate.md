# 2026-12-14: NET-REACH, an Allocate whose end leaves the allocation unknown deletes it

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decision 4.

## CI

49240238187 (98bd0efc5) had win-tidy, clang-cl and macOS reds, all fixed in 2f285b8d4 and 7b54fd549. Every other
finished red is the register's Sudan entry. The later runs are still queued.

## Cause of `crash-9de5c1c0…` (traced, then the prints removed)

The relay's unread success on a lost base was recoverable: the Allocate's retransmission draws the success again.
The cause was a copy of the authenticated Allocate with one byte flipped. The server's 401 to it came back under the
Allocate's ID, the released client took it as "nothing allocated" and ended without a delete, and the next Allocate
met 437.

## What landed

- **`TurnClient`:** some Allocate failures leave unknown whether the server made the allocation. The Allocate carried
  credentials and ended with no answer, a 401, or a 438 after more than one send.
  - In that case, released or not, the client deletes the allocation (a 437 counts as done) before it reports the
    failure.
  - If the delete fails, the client keeps the 5-tuple from an Allocate until the longest lifetime the server could
    have granted.
  - A 438 to one send is still retried at once.
  - `reset` with other credentials clears a kept 5-tuple.
- **`IceRelay`:** when a client goes from Allocating to Deleting, its users get their outcome at once. A user that
  joins later gets the allocation made anew once the delete is answered.
- **Delete oracle in `crd-fuzz-net-ice-host`:**
  - It waits for the latest Allocate's answer (success or error) or its last send (Rc). It still fails three
    committed inputs with a premature delete in `remove()`.
  - It is now keyed per 5-tuple. Search seed 4827 found `4aa53f6b…`: socket 0 was reclaimed for another address, and
    the oracle read two 5-tuples as one. That input fails on HEAD too.

## Evidence

- **Tests:** `test_turn.cpp` has two release sections, a new case of three sections and the kept 5-tuple in the
  wrong-password section. `test_ice.cpp` has an `[ice-relay]` case built on the harness's `alter_to_turn`.
- **Mutants:** 15, all killed.
- **linux-gcc-debug:** 214 of 220 `[net-reach]` cases pass. The 5 failures are the root-only cases, and 1 is skipped.
  The CTest guards and the fuzz arms pass, except `crd-check-registers` (the Sudan entry).
- **Pinned clang-tidy (LLVM 22):** clean on all five changed sources.
- **Corpora:** `9de5c1c0…` and `4aa53f6b…` added. The ice-host, ice-relay and turn-client corpora replay clean. Seed
  4828 ran 19,325 executions in 600 s with no finding.

## Next

- Audit the queued runs 49299042127, 49272743562, 49256667001 and 49240238187. No finished hosted run has yet compiled
  clang-cl or macOS `crd-net-tests` at a fixed commit.
- The `[.netns]` restore case with a TURN arm, then NET-REACH's Remaining items in row order.
