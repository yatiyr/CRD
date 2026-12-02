# 2026-12-02: NET-PATH, a connection polled once a 60 Hz frame fills its link

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path).
Design: [pacing](../design/network-foundation.md#congestion-control-and-pacing). All runs on this PC (WSL2
linux-gcc-debug and -release, MSVC win-debug); no cloud machine. **CI first:** nothing to fix: 46882016687 (f324cb42)
has no failed job (13 jobs running); 46912657456 (540c76d7) is pending.

## Cause and fix

Served once a 60 Hz frame over 100 Mbit/s and 2 ms, a connection reads each burst's ACKs two frames later: its flight
is two bursts. The flight-burst bound (half the flight that last ran dry, raised only by larger flights) came from a
flight that ran dry before any data: half the flight is one burst, so every frame sent the initial window (0.86 MB/s).
`QuicPathControl` now reads, at each ACK frame's end, whether the host's turn is a send quantum (1 ms,
`kCongestionSendQuantumNs`, moved to congestion.hpp) or longer and half the minimum RTT or more; such a host keeps the
controller's burst. The connection case's old `reductions == 0` held only while stuck; its 60 Hz arms now check 90% of
the link with the controller row's bounds (8 reductions, 1,000 drops).

## Evidence

- 60 Hz, 32 MiB, second half: handshake on exact timers 11.90 MB/s (3 reductions, 218 drops); handshake at the
  frames 11.53 (4, 213); frames 5% early or late 11.35 (4, 242). HEAD: 0.86 (0, 0). The 1 ms arm is unchanged.
- Board, `quic_board.py --workload bytes --window 65536 --fixed-windows`, 5 interleaved rounds against 540c76d7's
  board: 419 and 425 against 422 and 419 MiB per CPU-second, 682 and 682 against 652 and 640 per wall second, 16-17
  client waits a MiB on both (loopback turns 9-20 us). Reading the turn from `state()` on every burst cost 2-3% CPU.
- Rejected: ending the bound with the sampler's app-limited phase (60 Hz 11.46 MB/s; the board 640 and 605 against
  653 and 649 wall, client waits 25 against 16-17), or after two dry flights delivered (11.20; 653 against 675); the
  smoothed RTT (77%: a queue's delay held it just over two turns after a reduction); a third of the minimum RTT (the
  1 ms arm's window that fits the path lost packets).
- Teeth: HEAD's engine fails the first 60 Hz arm (8.57 against 11.25 MB/s); so does the smoothed-RTT variant.
- crd-net-tests (linux-gcc-debug): 1,241 cases, 1,233 pass and 8 skip, 1,969,848,999 assertions. MSVC win-debug
  builds and passes the changed cases. LLVM 22 tidy is clean on the changed sources; clang-format changes no added
  line. linux-gcc-public-checks (before the cached read): the 38 `crd-check`, `crd-no-` and `crd-net` CTests pass,
  interop rows among them. libFuzzer: net-quic-connection seed 8406, two jobs, 301 s, 24,466 runs; net-congestion
  seed 8407, 151 s, 306,798 runs; no find.

## Next

1. A deterministic arm for the send-quantum clause (a sub-millisecond turn of half the minimum RTT keeps the bound);
   today the board alone holds it.
2. The slow-start window held to the flight the burst leaves (the 60 Hz reductions and drops), then BBR's turn.
