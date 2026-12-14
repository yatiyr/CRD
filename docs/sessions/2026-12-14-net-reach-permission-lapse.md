# 2026-12-14: NET-REACH, a lapsed TURN permission reads Asked, and the relayed-permission fuzz oracle

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decision 6.

- **CI:** nothing from this track. The finished reds of 49299042127, 49272743562, 49256667001 and 49240238187 are
  the register's Sudan entry, or `test_turn_host.cpp:509` and the win-tidy names, both fixed before those runs were
  read. Push runs 49317666813 and 49312430323 were cancelled; 49322370739 (c1f6677a4) is pending.
- **Oracle (`crd-fuzz-net-ice-host`):** at every turn the relay reads a permission `Granted` only while the
  allocation's client believes it live. With df68fb847's `revive` reset removed, the committed corpus fails it.
- **Defect it found:** a wanted permission whose lifetime passed unrefreshed was never reported, so the relay kept
  `Granted`. That happens when a base is away past the permissions' 300 s and its allocation is resumed, or when
  every refresh answer is lost. Checks then went into a permission the server no longer held.
  - Fix: `TurnClient` reports the lapse (`on_permission`, code 0, outcome Pending), and `IceRelay` reads it `Asked`
    while the client asks again.
  - The answer that installs it again reports it once, whether a CreatePermission's or a ChannelBind's (section
    12.3). Before, a ChannelBind answered first left the permission unreported.
  - An answer arriving after its request's lifetime reports nothing.
- **`crd-fuzz-net-turn-client`:** its delete oracle still required the Allocate's success. 88c8f8dc6 and d5f5ef4c5
  delete after an answer or after the Allocate's last send, as the host target's oracle already reads, so this
  oracle now reads that rule too. A delete beside an unanswered Allocate still fails the corpus (mutant run).
  - Its permission oracle now requires an installed report only while the client believes the permission live,
    and a lapse report only after it no longer does.
  - Both inputs it found are in the corpus.

## Evidence

- New `[turn-client]` case (three sections) and new `[ice-host]` `[ice-relay]` case: the session resumes past 300 s
  and completes through the same relayed address, with no check refused and no Allocate. Both fail against HEAD's
  engine, the host case with `granted_unheld` 3508 and `send_dropped` 3.
- New seed `resumed-past-permissions` fails the oracle against HEAD's engine and passes after the fix.
- **Mutants**, all killed:
  - no lapse report: both cases and the seed fail;
  - a lapse read as `Refused`: the host case fails;
  - the ChannelBind path silent: the TURN case fails;
  - a stale install reported: the TURN corpus fails.
- **linux-gcc-debug:** `[net-reach]` passes 217 of 224, with 1 skipped. The 6 failures are the namespace-only cases.
  `[.netns]` passes 22 of 22 under `unshare -Urn`.
- **win-clang-cl:** `crd-net-tests` and both fuzz replays compile. The two new cases and both corpora pass.
- **Fuzz search (`linux-clang-fuzz-search`):** after the fixes, the TURN client ran 602,545 executions in 360 s and
  the ICE host 15,359 in 540 s, with nothing found. Static checks: the pinned clang-tidy (LLVM 22.1.8) reads all six
  changed sources clean.

## Next

- Audit 49322370739 and the push run on this batch's commit.
- Then NET-REACH's Remaining items in row order. First comes a `crd-fuzz-net-ice-host` input for 67955f1d1's
  QUIC-hears-no-channel-data cause, then the stale 5-tuple cases (S91 decisions 4 and 5).
