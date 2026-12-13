# 2026-12-13: NET-REACH, ICE's SDP attributes, the two-socket wait board and three LTO fixes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 16 ([S88](../design/network-foundation.md#ice-sdp)).

**CI first.** All 20 failed jobs of complete run 49041920488 (97c78b8f3) were read; ten were still running. All but
three fail only the register tests: S/RES/2841 is still unpublished, and ODS returns HTML for it and a PDF for 2840.
Those three were linux-gcc-shipping, linux-gcc-release and linux-gcc-relwithdebinfo, which also showed `turn.cpp`'s
LTO null check (fixed in d956777c0); shipping and release showed one new red, `fuzz_ice_host.cpp:262`
(`-Wstringop-overflow`). macOS failed only the TURN host IPv6 case, already fixed. A `-k 0` shipping build found the
same pattern in `test_ice_host.cpp:226` and a fortified `memcpy` from an empty span in `test_turn_host.cpp:321`. All
three are fixed: linux-gcc-shipping, -release and -relwithdebinfo now build `crd-net-tests` and the ice-host,
ice-sdp, turn and turn-client fuzz targets with no warning.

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
- Guards on linux-gcc-debug (`crd-check*`, `crd-no-*`, every `crd-fuzz-net-*` corpus, `crd-repository-tools`): all
  pass but the register tests (Sudan, above). `crd-no-std-containers-check` first caught `std::string` in the new
  test, now `String` and a fixed buffer.
- win-debug (MSVC): `[ice-sdp]` passes, and the corpus replays (12 inputs).
- Mutations, one per rule (5), each caught by `[ice-sdp]`: priority past 2^31 - 1 accepted, a zone read, the
  unspecified address taken, end-of-candidates in any case, raddr on relayed candidates alone. The committed corpus
  also catches the last one; the other four need inputs that only the fuzzer itself generates.
- LLVM 22 tidy: clean on all 8 changed C++ files once two local constants moved to namespace scope.
- `crd-fuzz-net-ice-sdp-libfuzzer`: 13,831,146 executions in 401 s, then 6,026,714 on the final code; no finding.
- Fine-wait case (`test_udp.cpp:626`): one full run measured 218 us for a 300 us wait, against its 250 us floor. It
  is the second such early end, after 202 us in the last batch; both came in full runs, first in the batch that
  landed the ring wait's loop (f3056e59d). Two candidate causes, neither measured yet: `TickClock`'s `reanchor`,
  which steps forward to MonotonicClock when the map lags and would end a wait early by the step, or the new loop.
  Recorded as Remaining and first in Next.

## Next

CI first: the rest of 49041920488 (ten jobs, among them linux-gcc-asan's ring wait, the first hosted proof of
f3056e59d) and the run for this push, with macOS's DF case. The register: read S/RES/2841 (2026) once the UN lists
it. The fine-wait early end: full `[net]` runs at HEAD against the 97c78b8f3 tree, logging TickClock against
steady_clock on a failure. Relayed candidates from `TurnClient` into ICE (TURN's client host on the I/O loop's
sockets), then the lite implementation; the settle seam; the loop's watch handle on the board; the rest of
NET-REACH's Remaining in order.
