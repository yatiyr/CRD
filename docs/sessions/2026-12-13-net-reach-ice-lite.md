# 2026-12-13: NET-REACH, ICE lite

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S90](../design/network-foundation.md#ice-lite).

## CI

- 49062956894 (4cc4b4a49): the same 11 failed jobs as the last batch read (the register's Sudan entry, S/RES/2841
  still unpublished: ODS returns HTML for it and a PDF for 2840), 18 still running. 49073880985 (faf482fe9) and
  49074256129 (ce9d9a237) are still queued: no hosted proof of ac8a2a67d yet.

## What landed

- `IceConfig::lite`: host candidates alone, one per IP address (section 5.2); no checklist, check, consent request or
  Ta. Section 6.1.1's roles both ways; a full agent facing a lite one answers a conflicting request with 487 and fails
  a pair a 487 answers rather than give up control; a lite agent repairs no conflict (section 7.3.1.1 is full-only).
- A full peer's first authenticated USE-CANDIDATE with ICE-CONTROLLING selects its pair for good (decision S90.2:
  a lite agent never proves return routability, so a later or replayed nomination changes nothing). Consent: the
  peer's requests on that pair renew it, 30 s without one ends the session (S90.3).
- Two lite agents (sections 6.2 and 8.2): one same-family pair completes both; of several, the controlling agent picks
  by RFC 6724's destination rules 2, 5, 6, 8 and 9 and signals RFC 8839's remote-candidates; the controlled agent (or
  a glare loser) completes on `IceAgent::conclude`. No consent between them (S90.4).
- `read_ice_attribute`: "ice-lite" and "remote-candidates"; `write_ice_remote_candidates`.
- `IceHost::restart` lets a generation's role change exactly when either side changed between full and lite.
- The RFC 8445, 8839 and 6724 texts were read from rfc-editor.org; their hashes are in `reach.ice`'s register note.

## Evidence

- `[ice-lite]` (8 cases): a full agent behind each NAT class and none completing with a public lite agent that sends
  no request and claims no Ta, consent held a minute; 32 seeds of loss, duplication and jitter; the unit rules;
  two lite agents (one pair, dual stack by remote-candidates, rules 2, 5, 6, 8 and 9, glare, no pair); on the I/O loop
  through a NAT, the grant held 40 s, a lite-to-full restart. `[ice-sdp]` gains both attributes, 16 malformed lines,
  every truncation and the round trip.
- Mutations: 29 of 29 fail a case (every rule above, the restart rule and four SDP rules). A 30th, the agent's own
  check gate for lite, survived: it was redundant with the absent checklist and is removed.
- win-debug: full `[net]` 1,233 cases (1,225 pass, 8 skipped), LLVM 22 tidy clean on the six changed C++ files,
  Allman check passes. linux-gcc-debug: `[ice],[ice-lite],[ice-sdp],[ice-host],[ice-gather],[ice-relay],[turn],
  [turn-client],[stun]` 157 of 159, the two failures the namespace cases needing root (as before). linux-gcc-release
  (LTO) builds `crd-net-tests` and `crd-quic-board` with no warning.
- libFuzzer, 600 s each, no finding: `crd-fuzz-net-ice` 573,170 executions (corpus 4 to 1,429),
  `crd-fuzz-net-ice-sdp` 18,527,090. The working corpus fails the nomination-from-a-controlled-peer and lite-pairing
  mutations; a new seed (`lite-renominated`) fails the reselect mutation. New seeds: `lite` and `lite-renominated`
  (ICE); `lite`, `remote-candidates` and `remote-candidates-rtcp` (SDP).
- Board (`IceAgent::consent` gained a branch on the guarded path): `quic_board.py --guarded 64 --baseline-guarded`,
  linux-gcc-release on WSL2, HEAD's tree against ce9d9a237's binary, both ends' MiB per CPU-second, best of 5:

| row | run 1 | run 2 |
|---|---|---|
| 1 MiB windows, unguarded / baseline | 884 / 878 | 876 / 898 |
| 1 MiB windows, guarded / baseline guarded | 868 / 876 | 871 / 887 |
| fixed 64 KiB, unguarded / baseline | 541 / 542 | 539 / 540 |
| fixed 64 KiB, guarded / baseline guarded | 522 / 537 | 529 / 534 |

  No row costs more than 2% in both runs (the unguarded path, which the change does not reach, moves as much).

## Next

CI first (49073880985, 49074256129, the rest of 49062956894). Then TURN's client host on the I/O loop's sockets, and
the rest of NET-REACH's Remaining in order.

