# 2026-12-07: NET-REACH, the floor across I/O loops and the route netlink reader

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 9. Contract: [S82](../design/network-foundation.md#ice-gathering),
[S83](../design/network-foundation.md#ice-host) decision 5.

## CI first

Complete run 47705588896 (2bec877f8): every completed red is `crd-check-registers` or the standards entries NET-PATH's
close marked (both pass at HEAD), plus TP-5 (registered third-party). Run 47743977452 (1939cdab1): its build reds are
the ones afd75afda fixed; its win-tidy job found two: `bugprone-inc-dec-in-conditions` in `test_ice_host.cpp` (already
hoisted at HEAD) and `readability-suspicious-call-argument` in `test_ice.cpp`'s backwards `carries` check, now named.

## What landed

- `IceFloor` is claimed, not checked then spent: `IceFloor::claim` takes its next time by one relaxed compare-and-swap,
  and `IcePacer::claim` and `claim_floor` replace `due` plus `spend` at all four sites (a check, a 5xx check again,
  consent, a gathering request), each before anything the transaction starts. `IceHostConfig::floor` gives the hosts
  of several loops one floor (injected, never a process global); a host's turn order follows its own sessions'
  claims (`IcePacer::claims`), never another loop's.
- `netlink_addresses` (`crd/net/netlink.hpp`): the one reader of route netlink address messages, portable (fields
  copied at their offsets, the layouts checked against the kernel's headers on Linux), for the RTM_GETADDR dump now
  and the interface monitor's notifications next. `host_addresses` reads through it, retries an interrupted dump
  (NLM_F_DUMP_INTR) on a fresh socket up to three times, and reads a cut datagram (MSG_TRUNC) as a failed dump. The
  old walk skipped the rest of a datagram after a malformed message and kept the dump's other entries; it now fails
  the dump (every address then reads as preferred, as when the dump cannot be read).

## Evidence

- win-debug and WSL2 linux-gcc-debug: `[netlink],[ice-host],[ice],[ice-gather],[stun]` pass (84 cases; 110 with
  `[io-loop]` on Linux); linux-clang-tsan: the floor, shared-floor, netlink and host-address cases pass. Corpora of
  netlink, ice, ice-host and ice-gather replay clean on both. LLVM 22.1.8 tidy clean on every touched unit.
- New cases: two hosts on one floor whose merged new transactions stay 5 ms apart while every session completes and
  keeps consent; eight threads claiming at one instant for 500 rounds (one winner each) and at times from one clock
  (winners at least the interval apart); a shared floor under 5 ms refused; three netlink cases (a dump over two
  datagrams, sizes, families and a full table, every malformed, error, overrun and interrupted case).
- Teeth: per-host floors fail the shared-floor case (the merged gaps); a load-then-store claim fails the thread case
  10 runs of 10; dropping the ifaddrmsg length check and ignoring NLM_F_DUMP_INTR each fail a netlink case.
- `crd-fuzz-net-netlink` (linux-clang-fuzz): 567.7 s, 41,698,889 executions, corpus 3 to 120, no finding.
- Board (`quic_board.py`, linux-gcc-release on WSL2, both ends' MiB per CPU-second, best of five interleaved rounds,
  two runs, HEAD against d10145471; new `--baseline-guarded` runs the baseline build's guarded arm in the same rounds):
  guarded by 64 sessions, 1 MiB windows 792 / 790 and 771 / 798 (medians 787 / 770, 763 / 768), fixed 64 KiB
  748 / 743 and 734 / 741; unguarded 791 / 799, 773 / 775, 737 / 735, 752 / 750. Within the two-run 2% rule: one
  run in four past 2%, its median level. Earlier runs not interleaved between the builds read 745 and 761 guarded
  against 772 and 781 (each against its own unguarded arm: 1.01 and 0.97 against 1.01 and 0.99), which is why the
  arm was added.

## Next

CI on this push. Then interface monitoring (netlink notifications through this reader, Windows and Apple change
notices, the socket set gaining and losing sockets), ICE lite, RFC 8839 candidates with libjuice interop, and TURN.
