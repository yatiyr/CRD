# 2026-12-14: NET-REACH, the TURN server host on an injected poller and its fuzz target

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 6](../design/network-foundation.md#turn-host).
Follows [every ICMP error relayed](2026-12-14-net-reach-relayed-icmp.md).

- **CI:** nothing from this track. Every newly finished red (49299042127's clang-cl and three ARM jobs, 49299036477's
  linux-gcc-arm64-debug and Windows repository checks) is the register's Sudan entry alone. Runs 49383825860,
  49370813573, 49356378314 and 49345283747 are still queued.
- **Landed:** `TurnServerHost` takes any `DatagramPoller` (NET-SIM's stand-in), listeners in the first slots and relays
  after; it closes every slot it opened (a refused listener's earlier ones too) and never destroys an injected poller.
  DF goes through the seam (`DatagramSocket::forbid_fragments`, refused by default), probed on a relayed socket the host
  opens and closes, no kernel socket of its own. A switch refused later drops a Send that asked DF (never sent
  fragmentable) and sends one that did not with DF still set; a socket that refuses fragmentation as it opens is
  recorded as keeping DF, so a DF Send through it needs no switch. Every relayed socket is now asked to allow
  fragmentation as it opens, also on a host whose probe failed (it kept the DF it opened with: the search's finding).
- `serve()` takes the socket `poll()` already checked: GCC's LTO saw a null dereference through the virtual seam.
- **Stand-in:** `datagram_poller_fixture.hpp`, framework-free, level-triggered as the contract says, with every
  refusal on the script's say and the host's contract breaches counted.

## Evidence

- Eight `[turn-host]` cases on the scripted poller (linux-gcc-debug in WSL): slots and teardown; Busy and refused
  sends; a datagram past its slot and a failed receive; no free slot (508, no draw); taken and kept ports drawn again
  and any other refusal ending the draws; EVEN-PORT's pair both or neither; DF probe refused, allow asked anyway, a
  refused allow keeping DF, a refused DF dropping; a refused listener leaving no socket open.
- `crd-fuzz-net-turn-host`: 8 seeds and the search's finding (`74035a76...`). Oracles: the poller's contract,
  conservation of every counter against the sockets', relays in count and range, live relayed addresses open and even
  under EVEN-PORT, nothing cut delivered, DF as asked, no allocation in a turn, every socket closed at the end. Two
  600 s libFuzzer searches (`linux-clang-fuzz-search`): the first found the DF case above; the second ran 349,708
  inputs clean.
- Twelve mutants each fail a case or the corpus: listeners left open, a refused DF sent anyway, a refused allow not
  kept, Busy passing over one, a refusal ending the flush, Permission not drawn again, the probe's slot kept, a
  truncated datagram handed on, receive errors not counted, every refusal drawn again, a pair's half kept, and the
  allow asked only where DF switches.
- crd-net-tests passed 1,561 of 1,569 cases (8 skipped); the turn, turn-host and ice-host corpora pass. win-debug
  (MSVC): `[turn-host]` 19 cases and the turn-host corpus pass. LLVM 22.1.8 tidy is clean on the four changed sources.
- Loopback board (linux-gcc-release; TURN arms; MiB per CPU-second at both ends, best of 5; HEAD/592dc07cc; run 2's
  arm order reversed): 1 MiB relayed 811/810 and 817/795, without trains 697/699 and 713/683, without DF 732/737 and
  709/721, allocated 863/857 and 856/845, server relays 796/790 and 800/800; fixed 64 KiB relayed 401/411 and 395/399,
  without trains 371/371 and 369/369, without DF 380/381 and 380/387, allocated 504/507 and 504/498, server relays
  405/401 and 395/393. The relay itself: 3196/3008 and 3201/2991 (1 MiB), 936/969 and 931/945 (64 KiB). No row is 2%
  down in both runs.

## Next

CI audit: 49383825860 and 49383809024 (592dc07cc), 49370813573, 49356378314, 49345283747, and this batch's run (the
first MSVC, macOS and ARM compile of the injected poller). Then NET-REACH's Remaining items in row order: the `settle`
test seam and the loop's watch handle on the board, then ICMP errors on Windows' and macOS' sockets.
