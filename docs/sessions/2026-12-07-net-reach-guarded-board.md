# 2026-12-07: NET-REACH, the shared socket and the consent gate on the loopback board

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 7. Contract: [S83](../design/network-foundation.md#ice-host).
CI: nothing to fix. Every red of complete run 47705588896 (2bec877f8) is `crd-check-registers`, which passes at HEAD
(abe6c431e); the push runs of 8eaa4aec5 to 547dae7d2 were cancelled, 47743977452 (1939cdab1) is pending.

## What landed

- `quic_board.py --guarded N` (`cerid_quic_board.cpp`): each end shares its socket with STUN, runs ICE over N sessions
  (the last paired; credentials and the server's candidate derived from fixed seeds, the client learnt peer-reflexive),
  then QUIC guarded by its `IceHost`; each end must report its connection guarded, nothing refused, STUN carried and
  nothing foreign. The CTest `crd-net-quic-board-guarded-check` runs it short.
- `QuicHostCounters::guarded`: connections an ICE pair carried when their first datagram left.
- `PathConsent::granted` takes the connection's hint (`QuicHost` keeps one per slot): the session that granted last is
  asked first, so a datagram asks one agent; the answer never depends on the hint.
- `IceHost::on_timers` polls a session only when due or changed: `IceAgent::revision` and `IceGatherer::revision` move
  with every call that may change what they send or when (trickled candidates included), and the deadline read at the
  last poll holds until then.

## Evidence (WSL2 linux-gcc-release; both ends' MiB per CPU-second, best of 5 interleaved rounds, two runs)

| row | 1 MiB windows | fixed 64 KiB |
|---|---|---|
| unguarded HEAD (1939cdab1) / 3b73eaf9f | 708 / 700, 731 / 746 | 439 / 436, 441 / 439 |
| 1 session guarded / unguarded | 756 / 734, 753 / 751 | 405 / 407, 435 / 440 |
| 64 sessions, every session walked and polled | 683 / 737, 694 / 773 | not run |
| 64 sessions, hint only | 755 / 773, 759 / 776 | 430 / 452, 437 / 447 |
| 64 sessions, hint and due polling | 796 / 770, 786 / 770 | 460 / 466, 457 / 463 |
| final unguarded / 3b73eaf9f | 770 / 776, 770 / 764 | 466 / 462, 463 / 463 |

A 64-session profile with the hint alone put `IceHost::on_timers` and `IceAgent::update_state` at 1.1% of the client's
samples and 1.9% of the server's; with due polling the 64-session rows are level. linux-gcc-debug: all of
`crd-net-tests` (1,398 cases, 8 skipped) pass, and `[ice-host],[ice],[ice-gather],[io-loop]` (83 cases) after the last
test; release CTest `crd-net-quic-board-guarded-check`, `-check` and `-link` pass; LLVM 22 tidy clean on the five engine
and test sources and the board. New checks: every grant asked with all 65 hints answers alike; a removed session's hint
moves to another consenting session; the test consent proves the host returns each connection's hint; an idle session
the application gives a candidate is polled at the next turn; `crd-fuzz-net-ice-host`'s oracle asks every hint (400 s of
libFuzzer, 58,660 executions, no finding; the corpus replays clean). Teeth: four mutations each fail `[ice-host]` (the
hint trusted without asking, the hint not kept per connection, `add_remote` not moving the revision, a changed session
skipped until due).

## Next

CI: the first hosted run of the NET-REACH commits (47743977452 or its successor). Then ICE restart, interface
monitoring, section 14.2's floor across loops (S83.5), ICE lite, RFC 8839 candidates and libjuice interop, TURN.
