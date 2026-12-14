# 2026-12-14: NET-REACH, an Allocate whose end leaves the allocation unknown deletes it

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decision 4.

- **CI:** 49240238187's win-tidy, clang-cl and macOS reds were already fixed (2f285b8d4, 7b54fd549). Its other reds
  are the register's Sudan entry. The later runs are still queued.
- **Cause of `crash-9de5c1c0…`:** the success the relay left unread on a lost base was recoverable, since a
  retransmission draws it again. The actual cause was a copy of the authenticated Allocate with one byte flipped. The
  server's 401 to it came back under the Allocate's ID, and the released client took it as "nothing allocated". The
  client ended with no delete, and its next Allocate met 437. Found with temporary prints, since removed.
- **`TurnClient`:** some ends of a credentialed Allocate leave unknown whether one of its sends made the allocation: no
  answer, a 401, or a 438 after more than one send. On such an end, released or not, the client deletes the possible
  allocation (a 437 counts as done). Then it either reports the failure or, after a challenge it would have retried,
  asks again while still Allocating.
  - If the delete fails, the 5-tuple is kept for the longest lifetime the server could grant.
  - `reset` with other credentials clears only a 5-tuple kept this way, never one kept for an allocation the client
    held.
  - A 438 to a single send is retried as before.
- **`IceRelay`:** a client that goes from Allocating to Deleting has its users told at once. A user that joins later
  has the allocation made anew once the delete is answered.
- **The host fuzz target's delete oracle:**
  - It waits for the latest Allocate's answer or its last send (Rc), not for its success. With a premature delete in
    `remove()`, three committed inputs still fail it.
  - It is keyed by 5-tuple. Keyed by socket, it read a reclaimed socket's two 5-tuples as one: `4aa53f6b…`, from seed
    4827's search.

## Evidence

- **Tests:**
  - `test_turn.cpp`: two release sections and a new case of five sections, covering an altered copy's 401, a 438
    after successes lost, a restarted server's 438, a single-send 438, and a held allocation's kept 5-tuple. The
    wrong-password section changed with them.
  - `test_ice.cpp`: an `[ice-relay]` case with an altered copy (`alter_to_turn`).
- **Mutants:** 19, one per rule, all killed.
- **linux-gcc-debug:** 214 of 220 `[net-reach]` cases pass. The 5 failures are the root-only cases, and 1 case is
  skipped. The CTest guards pass, except `crd-check-registers` (the Sudan entry).
- **Static checks:** the pinned clang-tidy (LLVM 22) reads every changed source clean.
- **Fuzzing:** both inputs are in the corpus, and the three corpora replay clean.
  - Seed 4828 ran 19,325 executions in 600 s with no finding.
  - After the revision, seed 4829 ran 15,575 executions in 600 s with no finding.

## Next

- Audit queued runs 49299042127, 49272743562, 49256667001 and 49240238187. The first hosted compile of this code on
  clang-cl and macOS will be the push run on this batch's last commit.
- The `[.netns]` restore case with a TURN arm, then NET-REACH's Remaining items in row order.
