# 2026-12-07: NET-REACH, ICE on the host's sockets

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), fifth slice. Contract: [S83](../design/network-foundation.md#ice-host).
CI: 47705588896 (2bec877f8) failed win-arm64-debug's `crd-check-registers` and the repository checks on four standards
entries NET-PATH's close left planned; abe6c431e had already marked them implemented (`check-registers.py` passes at
HEAD). 47730221899 pending, 47696320507 still running. Read from rfc-editor.org: RFC 8445 section 14.2 and appendix B.1.

## What landed

- `io_loop.hpp`: `IoLoopConfig::multiplexed` and `MultiplexHandler`: RFC 9443's first-byte split before admission,
  `foreign` and `multiplexed` counters, a greasing ingress handler refused (`IngressHandler::greases_quic_bit`).
- `ice_host.hpp`: `ice_open_sockets` and `IceHost` (routing by fragment and transaction, its own send queue by base,
  events, gathering stopped at completion). `ice.hpp`: `IceFloor` joined to `IcePacer`; consent and 5xx resends now
  spend it (S83 decision 2), `IceAgent::awaits`. `quic_client.hpp`: `QuicClientConnect::socket`.

## Evidence (this PC: win-debug; WSL linux-gcc-debug and linux-clang-fuzz)

- `crd-net-tests "[ice-host],[ice],[ice-gather],[io-loop],[stun],[quic-client]"`: 120 cases pass on MSVC win-debug
  and GCC 13; CTest `crd-no-*`, `crd-check*`: 20 pass.
- New: 3 `test_io_loop.cpp` cases (all 256 first bytes, cut STUN, trains, timers, refusals), 5 `test_ice_host.cpp`
  cases, 1 `test_quic_client.cpp` case (ICE then QUIC over real loopback sockets, opened on the client's second socket).
- Teeth: 15 mutations (floor, turn order, consent and resends unpaced, gatherer kept, gathering's end, response and
  prefix routing, socket choice, floor bound, demultiplexing, cut STUN, greasing, timers, connect socket), each failing.
- `crd-fuzz-net-ice-host` (new): 562 s of libFuzzer, 102,601 executions, corpus 4 to 715, 0 artifacts;
  `crd-fuzz-net-ice` again for the paced resends: 281 s, 246,665 executions, 0 artifacts.
- LLVM 22 tidy (win-debug database): every changed source clean after four fixes.

## Not proven here

- The QUIC host does not yet stop on a lapsed consent itself (decision S83.4): the application closes the connection.
- The 5 ms floor is per `IceHost`, not per process (decision S83.5). The loop's two new branches (`deliver`, `poll`)
  are not measured on the loopback board.

## Next

Interface monitoring (sockets added and removed), consent enforced in the QUIC host, ICE restart and lite, RFC 8839
candidates, libjuice interop; TURN.
