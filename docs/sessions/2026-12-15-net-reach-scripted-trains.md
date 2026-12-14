# 2026-12-15: NET-REACH, trains on the scripted poller

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decisions 5 and 6](../design/network-foundation.md#turn-host).
Follows [the injected poller](2026-12-14-net-reach-turn-host-injected-poller.md).

- **CI:** nothing from this track. The only finished reds since the last batch (49345283747's win-vs and Windows
  repository checks) are the register's Sudan entry. Every dispatched run is still queued with its preflight done, so
  none was cancelled and none dispatched.
- **Landed:** `ScriptedPoller` joins a coalescing socket's queued datagrams into trains as UDP GRO does: one peer, one
  codepoint, each as long as the first but a shorter last, up to 64 datagrams and the slot's bytes; a report, an empty
  datagram or one the slot cuts goes alone, and a slot of one datagram has segment 0 (as `read_control` sets it; the
  header's sentence saying every slot of a coalescing socket carries it was wrong and is corrected). Coalescing is the
  script's to offer (`coalesces`), so a host that asks and is refused reads into its batch. `read` counts each of a
  train's datagrams, `read_truncated` also those longer than the host's slot that a train slot holds whole, and
  `trains_read` the slots that held a train. `holds()` reads as `std::ranges::any_of` (LLVM 22 tidy's finding).
- `crd-fuzz-net-turn-host`: configuration bits for the host's ask, the poller's offer and one or two train slots; a
  peer's datagrams come in bursts of up to eight alike; a new oracle, `trains` equal to the trains read. Seeds
  `trains-split` (a batch of one, so a turn's bound falls inside a train) and `coalescing-refused`.
- **Windows' ICMP errors (Remaining item, unresolved):** this host took `IP_RECVERR`/`IPV6_RECVERR` but reported
  nothing on any loopback arm; `MSG_ERRQUEUE` as an input flag fails WSAEOPNOTSUPP; off-host ICMP (a TTL 1 send, a
  closed port on the WSL VM) never reached a UDP socket, not even as WSAECONNRESET, so there was no positive control.
  msquic 4504c535's `datapath_winuser.c` does not name the option; macOS is unprobed. The item stays open.

## Evidence

- New `[turn-host]` case: four alike and a shorter fifth, then one longer than a slot leading a train a shorter one
  ends: six datagrams relayed in order, one cut, two trains where the poller coalesces and none where it refuses.
- Mutants, each failing the case and the corpus: the split removed (conservation), the train count removed (the new
  oracle), the split's cut of a long datagram removed (the cut-datagram oracle). Before this batch no corpus input and
  no scripted case reached the split (the target never asked to coalesce).
- linux-gcc-debug crd-net-tests: 1,562 of 1,570 cases pass (8 skipped). The corpus (11 inputs) replays clean. A 600 s
  libFuzzer search (`linux-clang-fuzz-search`) ran 308,595 executions, corpus 11 to 1,370, no artifact.
- After the tidy fix: `[turn-host]` passes on linux-gcc-debug, win-clang-cl and win-debug, and the lane's CTest guards
  and `crd-fuzz-net-turn-host-corpus` pass but `crd-check-registers` (the Sudan entry).
- LLVM 22.1.8 tidy is clean on the four changed files. linux-gcc-release (LTO) builds both targets; `[turn-host]`
  and the corpus pass there, and the corpus replays on win-debug (MSVC).
- The kept finding `74035a76...` sets the new shape bits, so its program now coalesces; it still fails with last
  batch's fix reverted (no allow asked at open on a host whose DF probe failed), as `df-probe-refused` does.

## Next

CI audit: 49399653981 and 49399649178 (6e8498e9f), 49370813573, 49356378314 and 49345283747, all queued. Then
NET-REACH's Remaining in row order: the `settle` test seam and the loop's watch handle on the board, then TURN and
STUN over TCP, TLS and DTLS.
