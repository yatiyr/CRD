# 2026-12-07: NET-REACH, ICE restart and the CI sign and range fixes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 8. Contract: [S83](../design/network-foundation.md#ice-host).

## CI first (afd75afda)

Run 47743977452 (1939cdab1) failed four Build steps. Clang's `-Wsign-compare` failed both linux-clang-arm64 lanes on
`NLMSG_OK` in `host_addresses.cpp`: the netlink dump is now walked with unsigned offsets and the same bounds. Apple
clang's `-Wsign-conversion` failed macOS on `fuzz_ice.cpp`'s error code. GCC 13's LTO ranges read a byte loop in
`fuzz_ice_gather.cpp` as a 16-byte store past its array (linux-gcc-shipping); `Reader::take` now copies the bytes at
once. Rebuilt on WSL: linux-clang-tsan, linux-gcc-shipping and linux-gcc-debug; `[ice-gather],[ice],[ice-host]` (58
cases) pass and both corpora replay clean. The clang fixes are correct by construction; their first hosted proof is
the next run (47743977452's linux-clang-tsan failed on the same `NLMSG_OK` line). Complete run 47705588896
(2bec877f8, nine jobs still running): every completed red so far is `crd-check-registers` (fixed at abe6c431e), plus
TP-5 (MikkTSpace's shift, registered third-party, let be) on linux-gcc-asan.

## What landed

- `IceHost::restart` (RFC 8445 sections 9 and 12.1, read 2026-12-07 with RFC 8838 sections 13 to 15): the next
  generation added beside the session with new credentials and the old agent's current role; a completed session
  keeps its pair, consent and grant until the application removes it; a running or failed one ends at once.
- S83 decision 6: the host never retires a generation. The client migrates and removes its previous generation once
  the new path is validated (a failed validation falls back to the old pair); the server removes its own once its
  section 9.3.3 check of the left path has ended. A new pair with another remote address waits for QUIC NAT traversal.
- `crd-fuzz-net-ice-host` restarts sessions on both hosts. Its wire operations now always read their argument bytes,
  so a later operation keeps its place. A new seed restarts a completed session.

## Evidence (WSL2 linux-gcc-debug)

- Tests: `[ice-host],[ice],[ice-gather],[io-loop],[quic-client],[stun]` pass (130 cases); CTest `crd-check*`,
  `crd-no-*` and `crd-fuzz-net*` pass (53 of 53).
- The real-socket restart case passed five runs in a row, and six more once the client waits for validation.
- linux-gcc-shipping links `crd-net-tests` and the three ICE fuzz targets. The fuzz oracle's out-of-range hint is now
  all ones: GCC 13's LTO read the constant 64 as an index past the session table. Before the server waited for its check, it refused one
  datagram in two runs of three.
- Teeth: four mutations each fail a restart case: no role check, every generation kept, none kept, and a refused
  restart ending the session. The new seed fails "none kept" by the consent oracle.
- Fuzz (libFuzzer, linux-clang-fuzz): 601 s and 43,779 executions before the argument-byte change; 721 s and 23,755
  executions after it. No finding in either.

## Next

CI on afd75afda and this slice. Then interface monitoring, the floor across loops (S83.5), the netlink walk's own
test, ICE lite, RFC 8839 candidates with libjuice interop, and TURN.
