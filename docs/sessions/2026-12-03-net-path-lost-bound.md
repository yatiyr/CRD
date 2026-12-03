# 2026-12-03: NET-PATH, a send buffer's lost-byte search, and where the bulk gap to msquic lies

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost".
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (WSL2 linux-gcc-release, -debug and linux-clang-fuzz); no cloud machine. **CI first:** nothing to fix:
46967898427 has no failed job (8 still running), 46985946026 was cancelled, 46990987552 (8aba6772) is pending.

## Landed

- `QuicSendBuffer::next()` leaves its lowest-lost bound at the byte it found, and a resend that covers the bound moves
  it past the resend. Before, the bound moved only on a new loss or an acknowledgement, so every resend searched the
  bits of everything resent before it.
- Scratch timing (not committed): 140 losses spread over a 16 MiB buffer are resent in 1.0 ms, against 72.8 at HEAD.
- Invariant (no lost byte between the acknowledged end and the bound) checked by a temporary trap in `next()`: libFuzzer
  quic-stream 857,841 runs, quic-stream-set 604,066 and quic-connection 8,562 (seed 20261203, 200 s each), plus the
  debug `[quic],[stream],[qmux],[multipath]` cases (219), never fired.
- New case: a look that sends nothing, a partial resend, a loss below the bound, an acknowledgement that clears a
  loss's start, and a loss after every loss was resent. Teeth: a resend moving the bound 50 bytes too far fails 3 cases.

## Measured, not landed

- Board at HEAD (3 rounds, MiB per CPU-second both ends): 64 KiB windows 611 against msquic's 823 (client 1,001
  against 1,518); 1 MiB 626 against 805. The committed build against HEAD's (5 interleaved rounds, 64 KiB): 614
  against 606, medians 596 both; `crd-net-quic-board-check`, the 19 guard CTests and LLVM 22 tidy pass. Per GiB at
  64 KiB: client 0.79 s user and 0.25 s system against 0.56 and 0.14; server 0.50 and 0.19 against 0.50 and 0.12.
  About 40% of the gap is system time; strace and syscall tracepoints need root here, so syscalls are not counted yet.
- One `pacing()` call for the pacer's rate, burst and release quantum (one division where five ran each packet):
  400 grid rows identical, but client 1,005 against 1,015 MiB per CPU-second. Not landed.
- ACK rate: Cerid sends 17 to 18 ACK datagrams a MiB, msquic 8 to 9 (it asks for its send batch plus one with
  ACK_FREQUENCY when its send is scheduling-limited, src/core/send.c). A scratch threshold of 64 packets gave 12 a MiB:
  both ends' CPU +1.7% (612 against 602) and wall rate +16% (1,251 against 1,077 MiB/s), one 5-round run. Kept as
  named Remaining work.

## Next

1. The client's user time per packet: line-level `perf annotate` of `write_packet` and `write_streams` (14% self)
   and the two copies (memmove 6%); then the system-time split once syscalls can be counted.
