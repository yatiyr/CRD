# 2026-12-14: NET-REACH, a restored base's TURN allocation over real sockets, and stale permissions

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S91](../design/network-foundation.md#ice-turn-host)
decisions 5 and 6.

- **CI:** nothing from this track. 49256667001's clang-cl and macOS reds are `test_turn_host.cpp:509`, fixed by
  2f285b8d4 before that run was read. Its other finished reds, and those of 49299042127 and 49272743562, are the
  register's Sudan entry (S/RES/2841 is still HTML in ODS). Push run 49317666813 (249ece02d) is still pending.
- **The `[.netns]` arm (`[netns-turn]`, `test_ice_host.cpp`):** the case runs in a namespace of its own. A's one base
  is on a veth, and S85's `TurnServerHost` and B are on another. A's address leaves and returns through the kernel's
  notices (`HostAddressWatch`).
  - A session that is gathering when the address returns resumes the allocation: the same relayed address, the
    server's `allocated`, `ended` and `refused` unchanged, and the same `TurnClient`. The session completes with B
    through that allocation.
  - With no session there, the allocation is deleted and then made anew for a session that joins.
- **Defect it found (`IceRelay::revive`):** the relay's table of permissions asked for outlived the allocation. A
  session to a peer that the ended allocation had permitted read `Granted` and asked for nothing, so the server
  dropped every check (`no_permission`), and the session never completed. The table is now cleared when the
  allocation is made anew (RFC 8656 section 9: permissions belong to an allocation).
- **Shared fixtures:** `relaying_server` and `first_user_entry` (`turn_fixture.hpp`) replace five hand-built copies
  in `test_quic_client.cpp`, `test_turn_host.cpp`, `test_ice.cpp` and `test_ice_host.cpp`. `RealIce` puts its ICE
  host on the loop's clock.

## Evidence

- **New simulated case** (`[ice-relay]`, all platforms): an allocation made anew asks again for every permission. It
  failed before the fix, at completion. After the fix it passes, with the permission `Granted` on the new allocation.
- **Netns case:** before the fix, its second section failed (server `no_permission` 6, no completion). After the fix
  it passed 30 of 30 runs under `unshare -Urn` on linux-gcc-debug.
- **Teeth:** with the resume rule off (`false &&` before `relay.client->resume`), the first section fails five
  checks (relayed address, `allocated` 2, `ended` 1, `refused`, client). The tree was restored and rebuilt.
- **linux-gcc-debug:**
  - `[.netns]` under `unshare -Urn`: 22 of 22 cases.
  - `[ice-host]`, `[ice-relay]` and `[ice]`: 140 of 143. The 3 failures are `[.netns]` cases, which need a namespace
    and ran outside one.
  - `[net-reach]`: 215 of 222, with 1 skipped. The 6 failures are those same namespace-only cases, now including the
    new one.
  - The `[.netns]` set as `crd-net-router-namespace` runs it: 9 s on io_uring and 7 s on recvmmsg, against the
    600 s timeout. The new case takes 0.3 s and 0.5 s for its two sections.
- **Static checks:** the pinned clang-tidy (LLVM 22.1.8) reads the six changed sources and `test_turn.cpp` clean.

## Next

- The audit of push run 49317666813 (249ece02d), and of runs 49299042127, 49272743562, 49256667001 and 49240238187.
- A `crd-fuzz-net-ice-host` oracle that would have caught the stale-permission defect: a check goes through an
  allocation only under a permission that allocation's client asked for. Every existing oracle passed it.
- A resumed allocation whose base was away longer than its permissions' 300 s but within its own lifetime, with a
  peered session that then completes through it. The relay's table still reads `Granted` while the client re-creates
  the overdue permission.
- Then NET-REACH's Remaining items in row order.
