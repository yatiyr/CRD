# 2026-12-03: NET-PATH, asking for acknowledgements (draft-ietf-quic-ack-frequency-14's sending half)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-debug, -release, -public-checks, linux-clang-fuzz);
no cloud machine. **CI first:** nothing to fix: 46967898427 is green, 47001523154 (9ec54859) has no failed job.

## Counted first: picoquic's ACK cadence toward a Cerid client (4 MiB L4S relay rows, 16 MiB a run)

- picoquic (quicctx.c, timing.c) sets its gap to 2 packets and 1 ms once the extension is negotiated and keeps it until
  asked; unnegotiated it computes its own. Cerid's new `acks_received` counter: 1,065 to 1,944 ACK frames a run
  without min_ack_delay, 6,021 to 6,126 with it and nothing asked. Unasked, 3 of 9 runs took the step for a classic
  AQM (classic 65536); without the parameter 0 of 9. The mechanism is the cadence.

## Landed: the asking half (design S79), still behind `QuicConnectionConfig::ack_frequency`

- `quic_ack_request`: a quarter of the tightest sending path's window as a power of two from 2 to 32 packets, a quarter
  of its smoothed RTT (peer's min_ack_delay to 25 ms), the adaptive packet threshold as Reordering Threshold.
  `quic_ack_request_changed`: another threshold or reordering, or a delay outside half to twice; at most once an srtt.
- The frames ride data or probe packets only. Until the newest is acknowledged, PTO, RTT samples' cap, persistent
  congestion and a new path's validation take the largest delay in flight; a lost newest goes again with a new
  Sequence Number; a confirmed migration asks again. IMMEDIATE_ACK replaces a probe's and a PMTU probe's PING, and goes
  with nothing in flight, after a move, and with the last queued data when it fits.
- Asking, picoquic acknowledges 1,167 to 1,310 times a run and 9 of 9 rows pass. picoquic_interop.py gains
  `--ack-frequency` (asserts a Cerid client asks): 50 of 50 on and off. msquic 10 of 10 (now asserts Cerid asks
  msquic), ngtcp2 180 of 180.
- Tests: `quic_ack_request` at every bound; a 20 Mbit/s 50 ms simulator pair, with and without losing the first ask:
  the PTO never assumes less delay than the server takes (every client datagram), settles on the newest delay, the
  lost ask goes again, ACKs 474 against 3,007. crd-net-tests debug 1,262 cases pass (8 Windows skips). libFuzzer
  quic-connection 6,344 runs from the corpus and 12,777 from the new 0xEE asking seed, quic-recovery 205,644; no
  artifact. LLVM 22 tidy clean on the 7 changed sources; clang-format on the added lines.

## Found, why the default stays off

- After an early loss (CUBIC from 12 kB, 50 ms) the window stays below the path's 125 KB, and each packet holds it
  until the ACK of its group of eight: a byte's round trip 58.8 against 54.6 ms, the mean peak queue each 10 ms 10.1
  against 4.8 kB, similar windows; 1.35 against 1.46 MB/s (the test holds 90%). Not yet run with the option on: the
  60 Hz, polled-host, idle-restart and never-blocked connection tests and the grid.
- The loopback board (5 rounds, 1 MiB windows): asking moves nothing, 16 ACK datagrams a MiB both ways (45.6 data
  per ACK) and 610 against 641 MiB per CPU-second best, 588 against 584 median; msquic 9 a MiB, 824. The receiver
  takes 44-datagram trains and acknowledges once a train, above the 32-packet cap.

## Next

1. NET-PATH's bulk gap to msquic, the sender's user time per packet first: asking leaves the board's ACK rate as it
   was, so the ACK-rate lever is the cap past one train (picoquic's 64), measured there.
2. Before the default on: the ask sized so a window below the path's capacity loses nothing (the early-loss pair back
   to 98%), and the four connection tests and the grid run with the option on.
