# 2026-12-13: NET-REACH, ICE's SDP attributes, the two-socket wait board and three LTO fixes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 16 ([S88](../design/network-foundation.md#ice-sdp)).

**CI first.** All 20 failed jobs of complete run 49041920488 (97c78b8f3) were read; ten were still running. All but
three fail only the register tests: S/RES/2841 is still unpublished, and ODS returns HTML for it and a PDF for 2840.
Those three were linux-gcc-shipping, linux-gcc-release and linux-gcc-relwithdebinfo, which also showed `turn.cpp`'s
LTO null check (fixed in d956777c0) and one new red, `fuzz_ice_host.cpp:262` (`-Wstringop-overflow`). macOS failed
only the TURN host IPv6 case, already fixed. A `-k 0` shipping build found the same pattern in `test_ice_host.cpp:226`
and a fortified `memcpy` from an empty span in `test_turn_host.cpp:321`; all three are fixed, and linux-gcc-shipping
now builds `crd-net-tests` and every ICE and TURN fuzz target.

## What landed

- `ice_sdp.hpp`: `read_ice_attribute` and `write_ice_candidate` (design S88, decisions 1 to 3).
- `crd-quic-board --open-sockets N` and `quic_board.py --open-sockets N`: each crd-net end of every arm, a baseline
  build's included, gets N idle open sockets in its set. Each end reports `wait_sockets`, and the board fails an end
  whose waits did not all see N + 1 open sockets (`test_quic_board.py`, both ways).

## Evidence

- Board, two-socket set (`--open-sockets 1`). HEAD against 97c78b8f3's engine built with the same board source, MiB
  per CPU-second at both ends, best of five interleaved rounds, head/base, run 1 then run 2. Bound fixed before reading:
  the two-run 2% rule.
  - 1 MiB: 835/834, 824/839.
  - 1 MiB ring arm: 347/350, 349/349.
  - Fixed 64 KiB: 507/512, 526/525.
  - Fixed 64 KiB ring arm: 280/281, 281/279.
  - Level: no row is beyond 2% in both runs. Every end of every arm passed the wait-socket check.
- linux-gcc-debug: `[ice-sdp]` 6 cases (389 assertions); `[net]` outside a namespace, 1263 cases: all pass but the
  five `[.netns]` cases, which need a namespace (all 20 pass under `unshare -Urn`), and the fine-wait case below.
- Corpus replays and guards: the corpora of `crd-fuzz-net-ice-sdp` and `crd-fuzz-net-ice-host`, source routes and the
  include budget all pass.
- LLVM 22 tidy: clean on all 8 changed C++ files once two local constants moved to namespace scope.
- `crd-fuzz-net-ice-sdp-libfuzzer`: 13,831,146 executions in 401 s, then 6,026,714 on the final code; no finding.
- Fine-wait case (`test_udp.cpp:626`): one full run measured 218 us for a 300 us wait, against its 250 us floor. It
  is the second such early end, after 202 us in the last batch. The waits time themselves on `TickClock`; its
  `reanchor` steps forward to MonotonicClock when the map lags, which would end a wait early by the step. This is
  recorded as Remaining.

## Next

Relayed candidates from `TurnClient` into ICE (TURN's client host on the I/O loop's sockets), then the lite
implementation; the fine-wait early end (prove the TickClock step, end waits on the caller's clock); the settle seam;
the rest of NET-REACH's Remaining in order. Audit the rest of 49041920488 and the run for this push.
