# 2026-12-03: NET-PATH, the Windows stream host's ready set in AFD's poll before build 20348

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path); design: [stream host](../design/network-foundation.md#stream-host).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (win-debug, win-release, win-asan, the win-clang-cl object, WSL2 linux-gcc-debug); no cloud machine. **CI
first:** nothing to fix: 46967898427 (1f47d44d) has no failed job, 13 still running; 46970301614 was cancelled and
46985946026 (89505d70) is pending.

## Landed (last note's Next 1: the poll set's sleeping turns on hosts before build 20348)

- Before socket notifications, `TcpPoller` keeps its ready set on the same completion port in AFD's poll
  (`IOCTL_AFD_POLL` on its own `\Device\Afd` handle, ntdll resolved at run time): one pending poll a token naming the
  base provider socket, made again at the next wait after the host took the report, cancelled on close or on a wider
  interest, every pending poll cancelled and taken back before the set frees them. One take loop serves both decoders.
- `CRD_NET_STREAM_QUEUE=afd` forces it (new CTest arm `crd-net-stream-afd-poll`); `=0` keeps the poll set, whose long
  wait now sleeps in `WSAPoll` itself until a tick before its time, and whose tail resets the event before its one look.
- New case: a slot closed while its poll is pending takes a new socket at once and reports that socket's bytes (fails
  with the relist of a closed socket's completion removed, on the AFD arm).

## Evidence

Thread cycles per `TcpPoller::wait` (median of 10 interleaved rounds of 150 turns, run 1 / run 2), as in the last note.

| Idle | Path | Woken long | Woken short | Ready |
|---|---|---|---|---|
| 1 | notifications | 7,715 / 7,398 | 14,888 / 13,883 | 1,827 / 1,819 |
| 1 | AFD poll | 9,625 / 9,648 | 17,760 / 16,776 | 6,223 / 6,166 |
| 1 | poll set (new) | 13,653 / 12,914 | 38,711 / 37,075 | 7,946 / 8,035 |
| 1 | WSAPoll (61f77179) | 12,971 / 12,924 | 20,108 / 18,619 | 12,227 / 12,253 |
| 64 | AFD poll | 11,994 / 11,426 | 22,443 / 21,568 | 7,577 / 7,135 |
| 64 | WSAPoll | 47,025 / 45,141 | 66,653 / 63,802 | 56,843 / 53,348 |
| 256 | AFD poll | 12,370 / 13,490 | 24,551 / 27,474 | 7,927 / 8,667 |
| 256 | WSAPoll | 175,321 / 191,413 | 197,942 / 225,514 | 191,256 / 204,087 |
| 1,024 | AFD poll | 20,456 / 17,990 | 39,750 / 38,085 | 13,026 / 11,091 |
| 1,024 | poll set (new) | 1,113,706 / 1,566,848 | 2,467,182 / 3,543,107 | 1,108,528 / 1,620,555 |
| 1,024 | WSAPoll | 1,113,727 / 1,375,769 | 1,225,829 / 1,472,490 | 1,174,907 / 1,479,461 |

- AFD's poll beats 61f77179 on every cost row in both runs; its wake comes 2.3 to 13.9 us after the write against
  `WSAPoll`'s 2.8 to 19.2. The poll set's long wait meets `WSAPoll`; its sub-tick wait still looks twice (Next 1).
- Stream poller and QMux host cases (56) pass on win-debug and win-asan in all three modes, and on linux-gcc-debug;
  the win-clang-cl object builds. CTest `crd-net-stream-afd-poll`, `crd-net-stream-poll-set` and the `crd-no-*`/
  `crd-check*` guards pass; LLVM 22 tidy clean; clang-format changes no added line. The bench was temporary
  (build/track-c-scratch/afd-bench.diff), not committed.

## Next

1. The poll set's sub-tick waits (only `CRD_NET_STREAM_QUEUE=0` and a host refusing AFD reach them), then
   `TcpSocket::wait` and `TcpListener::wait_readable` on the fine wait. ARM64 builds the AFD path in CI only.
