# 2026-12-05: NET-PATH, a UDP socket asks for the host's most receive buffer and reports what it got

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 (linux-gcc-release, linux-gcc-debug) and win-debug
here; no cloud machine. **CI:** nothing to fix: 47436293543's only failure is win-tidy (fixed by 523cb3f6), one
win-asan shard still runs; 47460233964 (57cac316) is pending.

**Cause.** msquic's sockets ask `SO_RCVBUF` for INT32_MAX (`datapath_epoll.c`, also on Windows); the board's crd-net
sockets asked nothing. Read with `ss -uanm` during one round: msquic's servers held 425,984 bytes (the host's
`rmem_max` of 212,992, which Linux doubles for its bookkeeping) and crd-net's 212,992, and crd-net's offload server
dropped 10 and 62 datagrams at a full buffer against msquic's 4 and 20. The last note's "clamps the 8 MiB asked to
212,992" is corrected: the blast board's socket was granted 425,984.

**QUIC board** (`--workload bytes --host-buffer`, five rounds, the arms reversed every other round, two runs a window;
MiB per CPU-second both ends, best and median; reductions a GiB; server sleeps a MiB):

| arm | 64 KiB | 1 MiB | reductions | server sleeps |
|---|---|---|---|---|
| crd-net, the host's most | 785/782, 784/780 | 822/809, 834/830 | 6 to 12 | 3.9 to 4.4 |
| crd-net, the host's default | 729/726, 735/735 | 767/754, 775/770 | 35 to 39 | 7.7 to 8.0 |
| msquic | 804/776, 802/799 | 799/798, 795/784 | | 3.0 to 4.1 |

The larger buffer gives both ends 7% (64 KiB 1.07, 1 MiB 1.07 and 1.08) and halves the server's sleeps, which were
the trains of a sender cut back by its losses: crd-net now leads msquic by 3 to 5% at 1 MiB and trails by 2% at the
64 KiB best round (its medians 782 and 780 against 776 and 799).

**Landed.** `UdpOptions::receive_buffer_bytes` defaults to `kMostSocketBuffer` (INT_MAX: the host's most; 0 keeps the
host's default); `SocketFeatures::receive_buffer_bytes` and `send_buffer_bytes` report what the host granted. A
request past INT_MAX is asked as INT_MAX (it went negative before, which Windows stored as -1), and one a BSD or macOS
host refuses past `kern.ipc.maxsockbuf` is halved until taken (`size_buffer`, shared with `TcpOptions`). The board
program takes `--receive-buffer` and reports `receive_buffer`; `quic_board.py --host-buffer` adds the host's-default
arm. Tests: the granted buffers (a small ask below the default, u32's largest capped at twice `rmem_max` on Linux,
the default equal to the most), a TCP connection asking past the limit; all 1,298 crd-net-tests cases on
linux-gcc-debug (8 skipped), `[udp]`, `[quic-client]` and `[io-loop]` with `CRD_NET_UDP_RING=0`, `[.netns]` (11, in
`unshare -Urn`), the 20 `crd-check|crd-no-|crd-net-udp` CTests, `crd-net-quic-board-check` on release; win-debug
`[udp],[tcp]` (74 cases). Teeth: without the INT_MAX clamp and halving, win-debug fails three checks (granted 0).

## Next

1. CI: 47436293543's last shard; the first finished run holding 523cb3f6 through this batch (win-tidy, MSVC, ARM64,
   clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on TSan, the turn case's time on
   win-public-checks, this batch's buffer case on macOS where a lane builds it); the board check's time on hosted
   public-checks; win-debug-scalar's DX12 curve case.
2. Rotation (alternating slot: the next NET-PATH Remaining item without a batch since 2026-12-03, ACK_FREQUENCY on by
   default with its four connection tests first), carried whole: the 60 Hz collapse's spurious loss and a spurious tail
   drop's undo; the cap held to a turn's drain (v13 composite) and the drain rule's owed tests; a ceiling return that
   keeps the tail drop's lesson; NewReno's window under a frame at 60 Hz and 100 us after a halving; RFC 9002 7.8's
   unvalidated window; the hold's preconditions, the Prague sub-millisecond arm, the bottleneck fixture's 1 ms rows;
   BBR at most one batch in three; line cuts only on a body above 3% of the client's samples.
3. Bulk gap after it: the 64 KiB gap left (785 against 804 best); the client's 33 to 48 ms outside its calls; the
   startup-loss and simulator rows re-read with the larger buffer where they open real sockets.
