# 2026-12-13: NET-REACH, a connection's move between a direct and a relayed pair

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach); design: [S92 decision 4](../design/network-foundation.md#relayed-quic).

## CI

- 49115212829 (fbf7c8802): 22 failed jobs. Every one fails the register's Sudan entry (`un.res-2830-2026.sudan-renewal`;
  S/RES/2841 is still unpublished: ODS returns HTML for it). Two also fail `crd-net-udp-recvmmsg` on linux-gcc-release
  and -relwithdebinfo: the relay-only QUIC case read `relayed_wrapped != 0` after the echo. A fast host's echo ended
  before completion's ChannelBind, which waits one floor, so every datagram went as a Send indication, as decision
  S92.5 allows. The check now asks that the datagrams went through the relay. The ChannelData claim moves to the ping,
  after a second's wait for the bind. 49125466282's three finished reds are the register's only.
- Job 151083954628 (public-checks, the board check's next hosted run) is still running.

## What landed

- `QuicPathLimits` (quic_path_control.hpp): each path takes its socket's sizes as it starts. That covers the first
  path, a validated move's restart and a multipath path; `QuicPathControl::restart` takes `QuicPathSizes`.
- `QuicHost` gives every connection it builds the limits. A relayed path writes at most the host's largest datagram
  less 4 bytes and starts at what both legs carry. It never probes. With no route standing it takes the IPv6 leg's base.
- On a host with a relay, every datagram is written behind the header's room. The queue's slots hold that room beside
  the largest datagram, so a direct path keeps 1472 bytes. Each relayed socket is held while the socket under it is.
- `socket_open` refuses a relayed socket where fewer than 1200 bytes fit behind the header.

## Evidence

- `test_quic_client.cpp`, real loopback sockets through S85's server: two ICE restarts move a guarded connection
  direct, relayed, direct. On the relayed path there are no probes, the ceiling is at most 1468 and pings go through
  the relay. Back on the direct path, its state and ceiling return. Each side retires its last generation, with
  nothing refused or dropped. Passed 3 runs of 3.
- Simulated network with the TURN stand-in and one slot per socket: the relayed path is probed while its TURN socket
  is held back, and the probe waits, dropping nothing. Both ends validate it, then the connection moves there and
  back. The direct search reaches 1472 bytes each time.
- `test_quic_path_control.cpp`: a restart takes the sizes it is given.
- Mutants:
  - Five mutations each fail a case: room only while the active path is relayed, no relayed limits, no room in the
    slot, a restart keeping the old sizes, the held mask only for the active path.
  - The real-socket case kills the limits mutant. The room mutant survives it, because `migrate` moves at once, and
    the simulated probe case kills it.
- Test runs:
  - win-debug: all 1524 cases of crd-net-tests pass, in six shards.
  - linux-gcc-debug: the move's tags pass. The only reds were two `[.netns]` cases this host's user cannot run.
  - GCC release builds with no warning.
- Loopback board, linux-gcc-release: HEAD against 844497ba5, `--guarded 64 --baseline-guarded --workload bytes`,
  best of five interleaved rounds. Run 2 swapped the programs. Every row is within 2%.

| row | run 1 head / base | run 2 head / base |
|---|---|---|
| 1 MiB, unguarded | 862 / 863 | 854 / 858 |
| 1 MiB, guarded by 64 sessions | 855 / 867 | 859 / 852 |
| fixed 64 KiB, unguarded | 522 / 527 | 516 / 516 |
| fixed 64 KiB, guarded | 509 / 515 | 508 / 513 |

## Next

- A ChannelBind that failed is retried while its pair is selected.
- The relayed rows go on the loopback board.
- The public-checks job above is still to be read.
