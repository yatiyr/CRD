# 2026-12-13: NET-REACH, ICE lite

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S90](../design/network-foundation.md#ice-lite).

CI: 49062956894's 11 failed jobs are the ones read before (the register's Sudan entry; S/RES/2841 still returns HTML
from ODS, 2840 a PDF); 18 jobs still run. 49073880985 and 49074256129 are queued: no hosted proof of ac8a2a67d yet.

## What landed

- `IceConfig::lite`: host candidates alone, one per IP address; no checklist, check, consent request or Ta. Section
  6.1.1's roles both ways; a full agent facing a lite one keeps control through 487s; a lite one repairs no conflict.
- A controlling peer's first authenticated nomination selects for good (S90.2); its requests on that pair renew
  consent, which lapses 30 s after the last and is not restored by a later one (S90.3).
- Two lite agents: one same-family pair completes both; of several, the controlling agent picks by RFC 6724 (rules 2,
  5, 6, 8, 9) and the other completes on `IceAgent::conclude` with RFC 8839's remote-candidates (S90.4).
- SDP "ice-lite" and "remote-candidates"; `IceHost::restart` takes section 6.1.1's roles across full and lite.

## Evidence

- `[ice-lite]` 8 cases: every NAT class and none against a public lite agent (no request, no Ta, consent a minute),
  32 lossy seeds, the unit rules, two lite agents, the I/O loop through a NAT and a lite-to-full restart.
  `[ice-host]`'s real-socket case runs a lite server too: guarded QUIC on both hosts echoes beside consent.
  `[ice-sdp]`: both attributes, 16 malformed lines, truncations, round trip.
- Mutations: 30 of 30 fail a case; a 31st (lite's own check gate) survived as redundant and is removed.
- win-debug full `[net]`: 1,281 cases, 1,271 pass, 10 skipped. Tidy (LLVM 22) clean on the eight changed C++ files;
  Allman passes; CTest `crd-no-*`/`crd-check*` 19 of 20 (`crd-check-registers`: the Sudan entry). linux-gcc-debug:
  the ICE, TURN and STUN tags 157 of 159 (the two root-only namespace cases). linux-gcc-release (LTO) builds
  `crd-net-tests` and `crd-quic-board` with no warning.
- libFuzzer 600 s, no finding: `crd-fuzz-net-ice` 573,170 executions, `crd-fuzz-net-ice-sdp` 18,527,090. The
  working corpus fails two mutations; the new `lite-renominated` seed fails the reselect one.
- Board (`quic_board.py --guarded 64 --baseline-guarded`, linux-gcc-release, against ce9d9a237; both ends' MiB per
  CPU-second, best of 5; no row over 2% in both runs):

| row | run 1 | run 2 |
|---|---|---|
| 1 MiB, unguarded / baseline | 884 / 878 | 876 / 898 |
| 1 MiB, guarded / baseline | 868 / 876 | 871 / 887 |
| fixed 64 KiB, unguarded / baseline | 541 / 542 | 539 / 540 |
| fixed 64 KiB, guarded / baseline | 522 / 537 | 529 / 534 |

## Next

CI first, then TURN's client host on the I/O loop's sockets and the rest of NET-REACH's Remaining in order.
