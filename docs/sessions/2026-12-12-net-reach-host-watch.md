# 2026-12-12: NET-REACH, the host address watch, and the CI reds of the pause

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 10. Contract: [S84](../design/network-foundation.md#host-watch).
The track was paused on 2026-12-07 mid-slice and resumed today; this slice is the paused work, finished.

## CI first

- **ASan (fixed, deb53aea8).** linux-clang-arm64-asan failed on every run since 571e84620 (47768449308 to
  48853662021): stack-use-after-scope in `IceHost::remove` from `~IceHost`. The real-socket restart case declared its
  agents after the hosts (ice_host.hpp: a host outlives none of its sessions); the first real-socket case and the
  transport board's `Reach` had the same order. Reproduced at HEAD on linux-clang-fuzz; with the agents first all 21
  `[ice-host]` cases pass there, on win-debug and on linux-gcc-debug.
- **Legal register (open, waits on the UN's library).** Since 2026-12-11 every lane fails `crd-check-registers`,
  `crd-comply-sanctions-import` and `crd-repository-tools`: `un.res-2830-2026.sudan-renewal` ended on its sunset, as the
  guard is designed to ([UN resolutions](2026-11-01-comply-1-un-resolutions.md)). The Council renewed the measures on
  2026-12-11 by resolution 2841 (2026) until 12 February 2027 (press release SC/16536,
  https://press.un.org/en/2026/sc16536.doc.htm). The register reads a resolution only from its library record and
  pinned English text, and the library's newest record is still S/RES/2840 (2026) (checked twice today), so the entry
  is not written from the press release, the sunset is not moved and the five Darfur destinations are not dropped.
  Next: read 2841 through `register-review.py` once its record appears, deprecate 2830, repoint the destinations.
- **TSan (not reproduced).** 48607835412's linux-clang-tsan failed once at `test_udp_ring.cpp:680` (a ring socket
  reported readable after every datagram was taken). 300 serial and 480 contended runs (12 workers) of the case on
  linux-clang-tsan: no failure. Suspected cause, unproven: a replaced receive's end posted late by the host's fallback
  work after its arming thread ended. Open item; any fix in `wait_readable` is measured on the board first.
- Nothing else: every other failed job of 48853662021 fails only those three register tests.

## The host watch (S84)

`HostAddressWatch` (host_watch.hpp/.cpp): Linux and Android listen on route netlink's link and address groups (only
the kernel's datagrams count, `foreign` the rest; ENOBUFS is a notice), Windows on the IP helper's address and
interface notifications (callbacks only set an event), Apple on a routing socket (`route_notice`). A notice is a hint:
`poll()` reads `host_addresses` once and reports `host_address_changes` (Removed, Added, Changed). Where notices are
refused it re-reads every `reread_ns`; `notice()` is the embedder's hint. `host_addresses` no longer classes an
interface by another namespace's sysfs (the index must match).

Evidence: `test_host_watch.cpp` on win-debug, linux-gcc-debug, linux-gcc-release and linux-clang-tsan, its `[.netns]`
cases under `unshare -Urn` (and every `[.netns]` case as CI runs them, three times on the ring and twice on recvmmsg).
Eight mutations each fail a case: the interface ignored in matching, `deprecated` ignored, RTM_IFINFO no notice,
`notice()` ignored, a removal reported as added, no re-read when degraded, a foreign sender counted, the link group
not joined. `crd-fuzz-net-host-watch`: 558 s, 668,360 executions, no finding (scratch corpus); its committed corpus
replays on win-debug, linux-gcc-debug and linux-gcc-release. The release lane's `-Werror=unused-result` refused the
cleanup's discarded `system()` result after 30c506fc7 was pushed; fixed in the next commit.

## Next

The watch's changes drive `IceHost`: a removed base becomes a hole in the socket set, its pairs fail and the
application is told; an added address takes a free slot, gets a socket and is trickled (S84 "What uses it next"),
with the loopback board run before it lands.
