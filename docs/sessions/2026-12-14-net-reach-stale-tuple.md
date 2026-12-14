# 2026-12-14: NET-REACH, a base's 5-tuple holding an allocation the relay does not know of is served again

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decision 4 and the TURN client's errors (S89). Follows the
[expiry seed](2026-12-14-net-reach-channel-data-expiry-seed.md).

- **CI:** nothing from this track. Every newly finished red of 49272743562, 49256667001 and 49240238187 fails only
  the register's Sudan entry, or the win-tidy names and `test_turn_host.cpp:509` fixed before those runs; 49272743562's
  macOS passed on 4dbd30338. 49345283747 is still queued.
- **Defect (read from the code, not rebuilt on the parent):** a 437 to an Allocate put the socket on `TurnClient`'s
  mismatch list, cleared only by a third 5-tuple or a success. `IceRelay` allocates on socket 0 alone, so a base whose
  5-tuple met one 437 (a replayed Allocate's allocation, or one kept past the client's expiry by refreshes whose
  answers were lost) was never relayed again.
- **Fix (RFC 8656 section 7.2's note: such an allocation is the client's own orphan):** at a 437 the client deletes
  what the 5-tuple holds under its credentials and asks again, once per `allocate()` (a 437 to the delete as good).
  A delete refused (441: another user's) or unanswered, or a second 437, keeps the 5-tuple for the longest lifetime
  the server could grant and counts toward section 7.4's three. Kept 5-tuples are one table of three, each ending at
  its own time. The relay is unchanged: the client stays Allocating through the delete.
- **Fuzz oracles:** `crd-fuzz-net-turn-client` now requires the client still allocating after the first 437 of an
  `allocate()`; on the no-delete mutant the search failed it in 0.6 s, and that input is adopted
  (`0b8f0491…`). `crd-fuzz-net-ice-host` no longer excuses a 437 after the server answered a delete on that 5-tuple
  (a tightening with no failing input of its own).

## Evidence

- `test_turn.cpp`: a new case (own lost allocation; success forged into 437; second 437 and the 900 s wait;
  unanswered delete and the 600 s wait; Bob's allocation, 441, then served; Bob's credentials after a reset), and an
  unknown Allocate whose delete is lost, served once its 600 s from that delete end. Section 7.4's three-address case
  now holds Bob's allocations; its hold moves from 40 ms to 60 ms, the delete's round trip after the 437.
- `test_ice_host.cpp`: a replayed Allocate's allocation and one kept by refreshes with every answer lost, each
  followed by a session made anew that completes through the relay; the resume case's unanswered refresh also shows
  the 5-tuple kept at 590 s and a session served at 601 s with no 437.
- Five mutants (no delete at 437, no once-guard, no count at a failed delete, no keep at a second 437, a stale error
  after the retry) each fail cases; the lanes were rebuilt after the restore.
- linux-gcc-debug: crd-net-tests (1,557 cases, 8 skipped), the net fuzz corpora and the guards pass but
  `crd-check-registers` (the Sudan entry); win-clang-cl: `[turn-client]` and both
  host cases, and the turn-client and ice-host corpora replayed.
- Searches on linux-clang-fuzz-search with the fix: net-ice-host 419 s, 32,695 executions, no artifact;
  net-turn-client 238 s, 1,475,491 executions, no artifact (before the new oracle); with it, 298 s, 1,753,200 executions, no artifact.
- The pinned clang-tidy (LLVM 22.1.8) reads the five changed sources clean.

## Next

- CI audit: 49345283747 (5d22ce1cf) and this batch's push run, plus the open jobs of 49299042127, 49272743562
  (clang-cl), 49256667001 and 49240238187.
- NET-REACH's Remaining items in row order: a lost base's relay table entries freed, then every ICMP error on
  relayed sockets.
