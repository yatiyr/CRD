# 2026-12-05: NET-PATH, a bulk sender's ACK frame in 71% of its packets, measured and held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here; no cloud machine. **CI:** nothing to fix:
47460233964 has no failed job (13 still running).

**HEAD at 64 KiB** (`quic_board.py --workload bytes --rounds 5`, twice; MiB per CPU-second, best/median): crd-net
770/764 and 779/777, msquic 818/783 and 795/792; clients 1,374 and 1,377 against 1,504 and 1,439. Client profile (8 GiB,
user samples): AEAD 10.3%, `write_packet` 7.8, memmove 6.7, `write_streams` 3.5, `send_on_slot` 3.4, `pace` 3.2 (with
`pacing_rate` 2.1; a third of each is its division, a third its entry).

**Cause.** A new board field, `acks_sent` (landed), shows the client writing an ACK frame in 536,715 of a GiB's 755,726
datagrams at 64 KiB windows and 106,102 of 754,022 at 1 MiB. `QuicAckTracker::awaited_unreported` keeps the ACK in
every packet until a frame reporting a packet beyond PING (here the server's window updates) is acknowledged.

**Arm (held, `~/cerid-track-c-build/arms/2026-12-05-ack-written-rule.diff`):** the write settles the flag, so the ACK
rides the next packet once and a lost frame's report goes again with the ride a smoothed RTT on (quiche's and msquic's
rule). 3,589 and 3,940 ACK frames a GiB. Board against HEAD's binary and msquic, five rounds:

| window | arm | best | median | server | client |
|---|---|---|---|---|---|
| 64 KiB (two runs) | arm | 832, 844 | 832, 830 | 1,908, 1,940 | 1,475, 1,493 |
| | HEAD | 792, 783 | 776, 767 | 1,761, 1,808 | 1,439, 1,380 |
| | msquic | 801, 810 | 783, 798 | 1,754, 1,848 | 1,475, 1,441 |
| 1 MiB (one run) | arm, HEAD, msquic | 865, 837, 800 | 830, 798, 754 | | |

Every ack-eliciting arrival sets the deadline and only a write clears either, so with the arm the flag is dead (`owed`
is the deadline): landing it deletes the flag, its parameter and the fuzz model's field. Held because four cases HEAD
passes turn red (each alone, both binaries): the executor row (jittered 98.98 MB/s where 90% of exact 111.26 is held),
the ACK-frequency 200 ms row (asking 1.049 against 1.073 MB/s, 98% held), the SCReAM/GCC handover (aware 2,236,359
bytes where blind 2,224,922 plus 31,250 is held) and the multipath ACK-path case (4 moves where 2: the server returns
its PATH_ACKs to path ID 0 at 2,306 ms while it is still dark toward the client, then leaves at 2,382). Otherwise
clean: 1,288 of 1,300 cases (8 skipped), `[.netns]` 11, 19 guards, recovery and connection corpus replays, the
recovery libFuzzer 392,077 runs (seed 43), ngtcp2, picoquic and msquic interop, LLVM 22 tidy on five sources. Teeth:
HEAD's rule turns the new update and tracker cases red; with the ride off, the new lost-report case stays green (an
owed ACK repaired it at 20.25 ms, under the 22.2 ms smoothed RTT), so it must be reshaped.

**Real-socket rows at the larger buffer** (HEAD): the split link (1 Gbit/s, 10 ms each way, 8 and 64 MiB, five rounds)
crd-net 105 against msquic's 114 MiB/s wall, 116 against 105 MiB per CPU-second (the host's buffer arm 95 wall). The
simulator rows open no socket. The 100-packet queue row cannot run on this board, whose link check refuses drops.

## Next

1. CI: 47460233964's running jobs (MSVC, ARM64, clang-cl, win-asan, the `WSASendMsg` gather, the ring on TSan); the
   board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap batch two: land the written rule with the flag deleted, after the four reds are read to a cause against
   HEAD's values (the multipath return first), a lost-report case only the ride repairs, a second 1 MiB run, a lossy
   netem row and the split row against HEAD; then `pace` if still above 3% of the client.
3. ACK_FREQUENCY default: the five asking failures, the grid's `ack_every` arm, a release round with
   `--ack-frequency`, the CPU clause against msquic's ACK rate.
4. Rotation (startup-loss chain), carried whole as in the receive-buffer note's item 3; the split link's wall rate.
