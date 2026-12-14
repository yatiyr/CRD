# 2026-12-14: NET-REACH, a lapsed TURN permission reads Asked, and the relayed-permission fuzz oracle

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decision 6, [S86](../design/network-foundation.md#turn-client) decision 6.

- **CI:** nothing from this track. Every finished red in 49299042127, 49272743562, 49256667001 and 49240238187 is
  one of three things: the register's Sudan entry, `test_turn_host.cpp:509`, or the win-tidy names. The last two
  were fixed before these runs.
- **Oracle (`crd-fuzz-net-ice-host`):** at every turn, the relay reads a permission `Granted` only while the
  allocation's client believes it live. With df68fb847's `revive` reset removed, the committed corpus fails it.
- **Defect it found:** when a base was away past its permissions' 300 s and its allocation was resumed, the relay
  kept `Granted`. Checks went into a permission the server no longer held.
  - `TurnClient` now reports a wanted permission's lapse (`on_permission`: code 0, outcome Pending), and `IceRelay`
    reads it `Asked` until it is installed again.
  - It also lapses when every refresh answer is lost. That arm is proven at the client only, and the server may
    still hold the permission there.
  - The answer that installs it again reports it once, whether it is a CreatePermission's or a ChannelBind's.
    Before, a ChannelBind answered first left it unreported. An answer later than its request's lifetime reports
    nothing.
- **`crd-fuzz-net-turn-client` oracles:**
  - The delete oracle is restated, not weakened. It required the Allocate's success, but 88c8f8dc6 and d5f5ef4c5
    delete after an error answer or the last send. It now reads that rule, as the host target's does.
  - Its finding e360bd1d fails against c91628450's engine: an error answer after two sends, then a delete.
  - A delete beside an unanswered Allocate still fails the corpus (mutant run).
  - Installed is now reported only while the permission is believed live; 46bb72a2 found a stale one, now fixed.

## Evidence

- New cases, both failing against HEAD's engine:
  - `[turn-client]`, three sections;
  - `[ice-host]` `[ice-relay]`: resumed past 300 s, completes through the same relayed address with no check
    refused and no Allocate (HEAD: `granted_unheld` 3508, `send_dropped` 3).
- Seed `resumed-past-permissions` fails the oracle against HEAD's engine.
- Mutants, all killed: no lapse report, lapse read as `Refused`, ChannelBind path silent, stale install reported.
- **linux-gcc-debug:**
  - `[net-reach]`: 217 of 224, with 1 skipped; the 6 failures are namespace-only cases.
  - `[.netns]` under `unshare -Urn`: 22 of 22.
  - CTest guards: 18 of 19; `crd-check-registers` is the Sudan entry.
- **win-clang-cl:** `crd-net-tests` and both fuzz replays compile; the new cases and both corpora pass.
- **Fuzz search** (`linux-clang-fuzz-search`), after the fixes, nothing found:
  - TURN client: 602,545 executions in 360 s;
  - ICE host: 15,359 executions in 540 s.
- **clang-tidy** (LLVM 22.1.8): all six changed sources clean.

## Next

- CI audit: 49322370739, this batch's push run, and the open jobs of 49299042127 (clang-cl and macOS first),
  49272743562, 49256667001 and 49240238187.
- NET-REACH's Remaining items in row order:
  - first, a `crd-fuzz-net-ice-host` input for 67955f1d1's QUIC-hears-no-channel-data cause;
  - then the stale 5-tuple cases (S91 decisions 4 and 5).
