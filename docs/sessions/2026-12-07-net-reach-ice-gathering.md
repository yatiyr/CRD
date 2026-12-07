# 2026-12-07: NET-REACH, ICE gathering

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), fourth slice. Contract: [S82](../design/network-foundation.md#ice-gathering).
CI: 47723510116 (f1cefe72b) pending, 47705588896 and 47696320507 queued; nothing completed red. Read from
rfc-editor.org: RFC 8445 sections 5.1.1, 5.1.2.2 and 14.3 (60bb913e...), RFC 8421 (425046c2...), RFC 7721 sections 3
and 4 with table 1 (912e018b...), RFC 5389 section 12 (2dc3c887...); the register gains `reach.ice-multihomed`.

## What landed

- `host_addresses.hpp`: every interface's unicast addresses with kind and IPv6 flags (Windows `GetAdaptersAddresses`
  and `GetIfEntry2`; Linux and Android `getifaddrs`, a netlink `RTM_GETADDR` dump and sysfs; Apple `getifaddrs`,
  `SIOCGIFAFLAG_IN6` and link media). crd-net links `iphlpapi` on Windows.
- `ice_gather.hpp`: `ice_host_candidates` (section 5.1.1.1, RFC 7721 on reported flags only, RFC 8421's order) and
  `IceGatherer` (STUN and QUIC-reported server-reflexive candidates, classic answers, keepalives, rebinding).
- `ice.hpp`: `IcePacer`, one Ta for agent and gatherer; `IceEntropy`, the agent's draw shared instead of copied.

## Evidence (this PC: win-debug; WSL linux-gcc-debug and linux-clang-fuzz)

- `crd-net-tests "[ice],[stun]"`: 60 cases pass on MSVC win-debug and GCC 13. New: 19 `test_ice_gather.cpp` cases;
  in `test_ice.cpp` all 16 NAT class pairs again with gathered, trickled candidates, one Ta shared by gathering and
  checks, and a path through two 30 s NATs that completes a minute later only with 15 s keepalives.
- This PC's own addresses: loopback flagged, none chosen, every chosen address binds a socket.
- Teeth: 26 mutations, one per rule (exclusions, both privacy halves, reported stable privacy, head start, kinds,
  temporary order, RTO, keepalives, silent server, source check, classic answers, no NAT, 5xx, Ta, rebinding,
  preferences, stop, repeated reports, shared pacer, families, the mapping cap), each failing a case; all pass restored.
- `crd-fuzz-net-ice-gather` (new): 600 s of libFuzzer, 1,375,503 executions, then 300 s (958,517) on the final
  harness with stable-privacy flags; 0 artifacts.
- LLVM 22 tidy (win-debug database): changed sources clean after three fixes. CTest `crd-no-*`, `crd-check*`: 20 pass.

## Not proven here

- The Apple branch of `host_addresses` compiles only on the hosted macOS lane; no lane builds crd-net for Android
  (that lane's closure is crd-crypto); no lane tidies the Linux branch (GCC's -Werror build is its check).
- Windows' temporary flag (`IpSuffixOriginRandom`) is from Microsoft's documentation: this PC has no global IPv6.

## Next

ICE on the host's sockets: a socket per host candidate, interface monitoring, the agent beside QUIC in the I/O loop
with the 5 ms floor across sessions; ICE restart and lite, RFC 8839 candidates, libjuice interop; TURN.
