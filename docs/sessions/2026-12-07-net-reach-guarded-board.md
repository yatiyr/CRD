# 2026-12-07: NET-REACH, the shared socket and the consent gate on the loopback board

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 7. Contract: [S83](../design/network-foundation.md#ice-host).
CI: nothing to fix. Every red so far of complete run 47705588896 (2bec877f8, still running) is `crd-check-registers`,
which passes at HEAD; 47743977452 (1939cdab1) is queued, 47751487968 (5b18daa7a) pending.

## What landed

- `quic_board.py --guarded N`: each end runs ICE over N sessions on its socket shared with STUN (the last paired;
  credentials and the server's candidate from fixed seeds, the client learnt peer-reflexive), then QUIC guarded by its
  `IceHost`; each end must report its connection guarded (`QuicHostCounters::guarded`), nothing refused, STUN carried,
  nothing foreign. CTest `crd-net-quic-board-guarded-check` runs it short.
- `PathConsent::granted` takes the connection's hint (one per `QuicHost` slot): the session that granted last is asked
  first; the answer never depends on it.
- `IceHost` polls a session only when due or changed: `IceAgent::revision` and `IceGatherer::revision` move with every
  call that may change what they send or when; a change made by an event's handler after the poll has it polled at the
  next turn, which the host asks for at once.

## Evidence (WSL2 linux-gcc-release; both ends' MiB per CPU-second, best of 5 interleaved rounds)

| row (1 MiB windows unless named) | arm / reference |
|---|---|
| unguarded 1939cdab1 / 3b73eaf9f | 708 / 700, 731 / 746; fixed 64 KiB 439 / 436, 441 / 439 |
| 64 sessions guarded / unguarded, each datagram walking and each turn polling every session | 683 / 737, 694 / 773 |
| the same with the hint only | 755 / 773, 759 / 776; fixed 64 KiB 430 / 452, 437 / 447 |
| final: 64 sessions guarded / unguarded | 790 / 797, 781 / 799 |
| final: 1 session guarded / unguarded; unguarded / 3b73eaf9f | 790 / 788; 797 / 787, 799 / 798 |

The hint-only profile put the timers at 1.1% of the client's samples and 1.9% of the server's. linux-gcc-debug: all of
`crd-net-tests` (1,398 cases) before the last change, `[ice-host],[ice],[ice-gather],[io-loop]` (84 cases) after it,
CTest `crd-no-*`/`crd-check*` 19 of 19; release CTest board link, check and guarded check pass; LLVM 22 tidy clean.
New cases: all 65 hints answer alike; a removed session's hint moves on; the host returns each connection's hint; a
trickled candidate is checked at the next turn; an agent ended from `on_gathered` fails at the next turn.
`crd-fuzz-net-ice-host` asks every hint (686 s of libFuzzer, 103,664 executions, no finding; 751 inputs replay clean).
Teeth: six mutations each fail `[ice-host]` (hint trusted unasked, hint not kept, `add_remote` not moving the revision,
a changed session skipped until due, the revision adopted after the events, a change not asking for the next turn).

## Next

CI: the first hosted run of the NET-REACH commits. Then ICE restart, interface monitoring, section 14.2's floor across
loops (S83.5), ICE lite, RFC 8839 candidates and libjuice interop, TURN.
