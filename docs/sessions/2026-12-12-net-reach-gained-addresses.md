# 2026-12-12: NET-REACH, a free slot for each address the host gains

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 12, second half. Contract: [S84](../design/network-foundation.md#host-watch)
"Gained addresses" and decisions 9 to 12. Follows [free slots](2026-12-12-net-reach-free-slots.md).

**CI first.** In 49005625531 (f0c0842b8), macOS failed one case: Apple's loopback delivers a datagram after `send()`
returns, so the set's wait ended early on the still-readable socket. The test now waits for the source's datagram on
its handle alone (fba33a366). win-tidy found a const value parameter in `fuzz_host_watch.cpp`; a local strict run then
found a nested conditional in `IoLoop::take_up` and a test initializer. All three are fixed in 1f401a2bd. Every other
red job fails only the register tests. S/RES/2841 (2026) is still not in the UN Official Document System: its symbol
returns the HTML shell, while S/RES/2840 returns its PDF.

## What landed (2c7ee465c)

- `IceHost::on_addresses` runs `ice_host_candidates` over each read. An offered address that no socket holds is
  wanted, and `IceHostConfig::slots` opens a free slot for it in place. `IceSlotOpener` is the interface;
  `UdpSlotOpener` binds the set's `UdpSocket`s.
- The loop tells its multiplex handler each verdict on a shared socket (`MultiplexHandler::on_slot`:
  `SlotTurn::Taken`, `Refused` or `Closed`). A slot becomes a base only on `Taken`.
- A base that is taken up goes to every session whose agent accepts it. Each session gets a local preference that
  session has free (`IceAgent::preference_used`). The candidate then goes to the gatherer, and `on_gathered` fires
  again. `host_candidates()` lists the bases served, for `add()` and `restart()`.
- Decisions 9 to 12:
  - When no slot is free, a socket whose address is gone is reclaimed. It is opened only after the loop reports it
    `Closed`.
  - A slot that lacks the ECN or DF the set's sockets carry is closed again. So is one the loop refuses.
  - Opens are retried after 1 s, doubling up to 32 s.
  - A slot whose address leaves, or that another hand closes, while it is opening becomes free again.
  - A base the application closes is lost and becomes free.

## Evidence

- Five new IceHost cases, one new `[io-loop]` case and one `[.netns]` case. On win-debug the whole net suite passes
  (1430 cases, 8 skipped). On linux-gcc-debug every case outside `[.netns]` passes, and all 17 `[.netns]` cases pass
  three times under `unshare -Urn`. The netns case runs in a namespace of its own, because the router fixture's
  addresses would take its slots. In it, the kernel's notice of `ip addr add` opens a slot. The candidate is trickled,
  and once the first base's address leaves, the session completes over the new base.
- 16 mutations each fail a case: offers, preferences, gating, re-arming, features, refusals,
  backoff, reclaims, opening, closing and the host list.
- `crd-fuzz-net-ice-host`: A gets a free slot and two addresses to gain, with failed and loop-refused opens. A socket
  that is no base is never granted and sends nothing. The loop's count of slots taken up equals the host's.
  `host_candidates()` lists served bases only. A new `gained` seed covers opening, reclaiming and two restarts.
  libFuzzer on linux-clang-fuzz ran 591 s: 12,832 executions, the corpus grew from 7 to 864, and nothing was found.
  That is 21 executions a second, against 33,526 for the last run, because the oracles now check three sockets.
- Loopback board, `--guarded 64` against fba33a366, MiB per CPU-second (both ends), HEAD/base, runs 1 and 2:
  - 1 MiB: unguarded 862/872 and 854/866 (-1.1%, -1.4%); guarded 868/874 and 849/860.
  - 64 KiB fixed: unguarded 827/820 and 828/816; guarded 817/815 and 819/816.
  - Every row meets the two-run 2% rule.

## Next

Relayed candidates (TURN, RFC 8656), the lite implementation and RFC 8839's candidate syntax for interop with
libjuice and libnice, in the row's Remaining order.
