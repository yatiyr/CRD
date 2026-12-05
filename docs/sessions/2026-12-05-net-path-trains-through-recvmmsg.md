# 2026-12-05: NET-PATH, a coalescing socket reads its trains through recvmmsg by default

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 (linux-gcc-release, linux-gcc-debug) and win-debug
here; no cloud machine. **CI:** nothing to fix: 47436293543's only failure is win-tidy (fixed by 523cb3f6), two jobs
still run; the later runs were cancelled by newer pushes.

**The ring's GRO blast loss, traced.** The blast board now prints the buffers granted, the host's drops for a full
receive buffer (`/proc/net/snmp` RcvbufErrors), the wall to the last datagram, and the receive calls and waits. Every
lost datagram is a receive-buffer drop (drops times 32 equals the loss in every GRO round, the loss itself in every
single round): the host clamps the 8 MiB asked to `rmem_max` (212,992 here), so the board races the receiver's drain.
Sweeping the coalescing ring's buffers (12 rounds at 64, 256 and `recvmmsg`, 6 at the rest; medians):

| buffers | 4 | 8 | 16 | 32 | 64 | 128 | 256 | recvmmsg |
|---|---|---|---|---|---|---|---|---|
| received of 400 thousand | 379,536 | 385,552 | 375,536 | 372,688 | 370,304 | 360,608 | 350,240 | 376,768 |
| receiver ns a datagram | 121.5 | 118.5 | 119.0 | 122.0 | 122.0 | 124.5 | 132.0 | 114.5 |

The cost and the loss grow with the count: a train fills most of a 68 KiB buffer and the host takes the buffers in
turn, so the copies spread over the whole ring (2.4 MB at 64, 9.8 at 256) where `recvmmsg` refills the first few of
the caller's slots. No count beats `recvmmsg` on CPU; 4 buffers collapse in two rounds of six (318 and 329 thousand).

**QUIC board** (`--workload bytes`, five interleaved rounds, two runs a window; both ends' MiB per CPU-second, best
and median, against HEAD's 64-buffer ring): `recvmmsg` for coalescing sockets +2.0/+1.4% and +1.2/+3.7% at 64 KiB,
+3.3/+2.7% and +2.5/+5.9% at 1 MiB (server +1.6 to +5.2%); a 16-buffer ring +2.5/+1.9% and 0/0% at 64 KiB,
+0.7/+2.9% and +1.7/-0.3% at 1 MiB. msquic stays 4 to 12% ahead of HEAD's arm and 4 to 8% ahead of the
`recvmmsg` arm at the best round.

**Landed:** `UdpOptions::ring_trains` (off): a coalescing Linux socket reads its trains through `recvmmsg` unless it
asks for the ring; a socket that does not coalesce keeps the ring (the single rows: 340 to 381 thousand received at
361 to 410 ns against `recvmmsg`'s 292 to 304 thousand at 398 to 428). It reports no refusal, having asked for none.
The ring's train path stays proven: the coalescing UDP case and the coalesced QUIC host case run with and without
`ring_trains`, and the open case checks both defaults. The board keeps rows for 8, 64 and 256 buffers.
Tests (debug): all 1,296 crd-net-tests cases (8 skipped), `[udp]` and `[quic-client]` again with
`CRD_NET_UDP_RING=0`, `[.netns]` (11 cases), the `crd-check`, `crd-no-` and `crd-net-udp` CTests; win-debug builds
crd-net-tests and passes `[udp]` and `[quic-client]` (61 cases, 8 skipped); clang-format clean on the added lines.

## Next

1. CI: 47436293543's two running jobs; the first finished run holding 523cb3f6 through this batch (win-tidy, MSVC,
   ARM64, clang-cl, the stream fuzzer's MSVC build, the `WSASendMsg` gather, the ring case on TSan, the turn case's time
   on win-public-checks); the board check's time on hosted public-checks; win-debug-scalar's DX12 curve case.
2. Bulk gap batch two: the server's sleeps (7 to 8 a MiB against msquic's 3.4) by a means that does not cost the server
   what the client saves; the client's 33 to 48 ms outside its calls; the msquic ratio in five rounds both orders.
3. Rotation after it, carried whole: the 60 Hz collapse's spurious loss (a loss on an empty queue teaches the cap
   16,192 bytes) and a spurious tail drop's undo; the cap held to a turn's drain with a reading that can pass the rate
   sent and a turn that is not the shortest gap, then with the drain rule (v13) as one composite, and the drain rule's
   owed tests; a ceiling return that keeps the tail drop's lesson; NewReno's window under a frame at 60 Hz and 100 us
   after a halving; RFC 9002 7.8's unvalidated window; the hold's preconditions, the Prague sub-millisecond arm, the
   bottleneck fixture's 1 ms rows; BBR at most one batch in three; line cuts only on a body above 3% of the client's
   samples; a socket's granted receive buffer reported (the host clamps what is asked, unseen today).
