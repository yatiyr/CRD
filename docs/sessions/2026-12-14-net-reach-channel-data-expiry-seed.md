# 2026-12-14: NET-REACH, a fuzz seed for the channel data that ends an allocation

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host).
Follows the [permission lapse](2026-12-14-net-reach-permission-lapse.md).

- **CI:** nothing from this track. The new reds are win-vs, win-arm64-debug and the Windows repository checks of
  49299042127 and 49272743562. Each fails only on the register's Sudan entry (`crd-check-registers`,
  `crd-comply-sanctions-import`, and `crd-repository-tools`' UN-embargo case).
- **Closed: an input for 67955f1d1's cause.** Its search input was lost. The last notes said the cause was read from
  the code and not reproduced. New seed `channel-data-past-expiry` (`seed-6df01cdb7dd8e1ed`) runs as follows:
  - Two sessions complete through socket 0's allocation. Consent is kept across 25 s jumps, and the allocation's
    Refresh is dropped each time it is sent (553 s, 578 s and 600.6 s).
  - At 601.09 s, past the 601.01 s expiry and with no host timer due, the poll reads the server's ChannelData on an
    unbound channel. The relay runs the client's timers and the allocation ends inside `IceHost::on_channel`.
  - Session 0 then restarts. Its new generation joins the relay, which revives the allocation (Due). More of the
    server's channel data on socket 0 is then not the relay's, so it goes to QUIC.
- **Results:**
  - With `note_routes` removed on HEAD, the host still names socket 0 relaying there, and the seed fails
    `QuicSide::seen` (line 307: the server's bytes 64 to 79 on a relaying socket).
  - The committed corpus passes on that mutant, so the seed is the corpus's first input to cover this fix.
  - HEAD passes all 13 seeds and the 26-input corpus.
  - The seed was built against the dumped wire and the host's `on_channel` trace. Without the restart, the same
    expiry fails only the orphan oracle (a session still Completed one turn after its allocation ended), because an
    ended allocation that was not released takes the server's data (`Taken`).

## Evidence

- linux-gcc-debug `crd-fuzz-net-ice-host`: seeds and corpus pass on HEAD; the mutant fails this seed alone; the lane
  was rebuilt after the restore and passes again.
- linux-gcc-debug CTest guards and the corpus test: all pass but `crd-check-registers` (the Sudan entry).
- linux-clang-fuzz `fuzz.py replay --target net-ice-host` and win-clang-cl's replay exe: 26 inputs, all pass.
- The pinned clang-tidy (LLVM 22.1.8) reads `fuzz_ice_host.cpp` clean. clang-format changes none of the added lines.

## Next

- CI audit: this batch's push run, plus the open jobs of 49299042127, 49272743562, 49256667001 and 49240238187
  (clang-cl and macOS first).
- NET-REACH's Remaining items in row order, starting with the stale 5-tuple cases (S91 decisions 4 and 5).
