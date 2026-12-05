# 2026-12-05: NET-PATH, a UDP socket asks for the host's most receive buffer and reports what it got

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 and win-debug here; no cloud machine. **CI:** nothing
to fix: 47436293543's only failure is win-tidy (fixed by 523cb3f6), one shard runs; 47460233964 is pending.

**Cause.** msquic's sockets ask `SO_RCVBUF` for INT32_MAX (`datapath_epoll.c`, Windows too); crd-net's asked nothing.
`ss -uanm` in one round: msquic's servers held 425,984 bytes (twice `rmem_max`, Linux's bookkeeping), crd-net's
212,992, and crd-net's offload server dropped at least 10 and 62 datagrams at a full buffer against msquic's 4 and 20
(100 ms samples). The last note's "clamps the 8 MiB asked to 212,992" was wrong: that socket held 425,984.

**QUIC board** (`--workload bytes --host-buffer`, five rounds, arms reversed every other round, two runs a window;
MiB per CPU-second both ends, best/median; reductions a GiB; server sleeps a MiB):

| arm | 64 KiB | 1 MiB | reductions | sleeps |
|---|---|---|---|---|
| crd-net, the host's most | 785/782, 784/780 | 822/809, 834/830 | 6 to 12 | 3.9 to 4.4 |
| crd-net, the host's default | 729/726, 735/735 | 767/754, 775/770 | 35 to 39 | 7.7 to 8.0 |
| msquic | 804/776, 802/799 | 799/798, 795/784 | | 3.0 to 4.1 |

Both ends gain 7 to 8% and the server's sleeps halve: crd-net leads msquic by 3 to 5% at 1 MiB and trails by 2% at
the 64 KiB best round (medians 782 and 780 against 776 and 799).

**Landed.** `UdpOptions::receive_buffer_bytes` defaults to `kMostSocketBuffer` (INT_MAX; 0 keeps the host's default);
`SocketFeatures` reports the receive and send buffers granted. A size past INT_MAX is asked as INT_MAX (it went
negative, which Windows stored), and one a BSD or macOS host refuses is halved until taken (`size_buffer`, shared with
`TcpOptions`; unproven until a lane builds crd-net on macOS, MAC.1). `crd-quic-board --receive-buffer`, its
`receive_buffer` report, `quic_board.py --host-buffer`. Tests: the granted buffers (a small ask, u32's largest at twice
`rmem_max`, the default equal to the most), TCP past the limit; linux-gcc-debug all 1,298 crd-net-tests cases,
`[udp],[quic-client],[io-loop]` with `CRD_NET_UDP_RING=0`, `[.netns]` (11, `unshare -Urn`), 20 guard CTests, the board
check on release; win-debug all 1,296 cases (Registered I/O's 9 among them). Teeth seen: no clamp or halving fails
three win-debug checks; a 0 default fails the default's check (212,992 against 425,984); no `--receive-buffer 0`
fails two board unit tests.

## Next

1. CI: 47436293543's last shard; the first finished run holding 523cb3f6 through this batch (win-tidy, MSVC, ARM64,
   clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on TSan, the turn case's time on
   win-public-checks); the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. The interop rows once with the peer program's larger buffer (`cerid_quic_peer` takes the new default).
3. Rotation (the alternating slot: a Remaining item without a batch since 2026-12-03, ACK_FREQUENCY on by default with
   its four connection tests first), carried whole: the 60 Hz collapse's spurious loss (a loss on an empty queue teaches
   the cap 16,192 bytes) and a spurious tail drop's undo; the cap held to a turn's drain with a reading that can pass
   the rate sent and a turn that is not the shortest gap, then the drain rule (v13) as one composite, and its owed
   tests; a ceiling return that keeps the tail drop's lesson; NewReno's window under a frame at 60 Hz and 100 us after
   a halving; RFC 9002 7.8's unvalidated window; the hold's preconditions, the Prague sub-millisecond arm, the
   bottleneck fixture's 1 ms rows; BBR at most one batch in three; line cuts only on a body above 3% of the samples.
4. Bulk gap: the 64 KiB gap left (785 against 804 best); the client's 33 to 48 ms outside its calls; the startup-loss
   and simulator rows that open real sockets re-read with the larger buffer.
