# 2026-12-02: NET-PATH, a window at its maximum told each eighth read at the doubling pace

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [stream set](../design/network-foundation.md#quic-stream-set).
All runs on this PC (WSL2 linux-gcc-debug, -release, -public-checks, linux-clang-fuzz); no cloud machine. **CI first:**
nothing to fix: 46860208420 (9aa9eaba) has no failed job (seven still running); 46874504841 was cancelled.

## Landed

- `QuicReceiveWindow::step()`: 8 at the window's maximum while read at the pace that would double it (an eighth within
  half a round trip), else 2. Unit model (paced peer, 64 KiB, 50 ms, never blocked): at least 85% of the window a
  round trip; HEAD's rule 36,283 B (55.4%). 4 MiB windows the path never fills (1 Gbit/s, 2 ms, 32 seeds) equal HEAD
  exactly: 72 reductions, 6,560 drops, 143,296 sender ACK frames; an ungated eighth read 80, 7,304 and 524,088.
- No PMTU probe joins a flight in a recovery period (Linux's TCP probes only in Open); with nothing in flight one may
  go. With the step, the LEO handover case's 50 ms queue (5,710 drops in 3 s) took three 1472-byte probes and settled
  at 1471; with the rule 1472 in 3 probes. New case: at 2% loss the searches end inside the first 1.3 MB of 8 MiB
  (5.01 against 5.07 MB summed over 8 seeds without the rule); a gate on the period alone never ended the lossy case.
- Restated: the 1 ms-turn case claims zero loss for a window the path holds, and for 1 MiB no more than a 50 us host
  (HEAD's 1 MiB zero was 50 drops at an 848 KB peak; with the step 1 ms reads 3 reductions and 192 drops, 50 us 3 and
  219; a fourfold coarse burst reads 2,368). The spill case's flood is no longer held by a 16 KiB stream window.

## Evidence

- crd-net-tests linux-gcc-debug: 1,231 cases, 1,843,524,767 assertions pass. Six interop CTests pass (ngtcp2,
  picoquic, msquic, nghttp3, quiche, board check). LLVM 22 tidy clean on the changed sources.
- libFuzzer (seed 20261204, 240 s, scratch): -quic-stream 925,909 runs, -quic-stream-set 690,227, clean; corpora
  replay clean, as do -quic-connection's 78 and -quic-pmtu's. Seed `window-eighth-at-maximum`
  (seed-e2814b3969184811) fails a build whose updates ignore step().
- Board against HEAD (MiB per CPU-second, wall MiB/s): loopback 1 MiB 623 against 625 (1,026 against 1,103), 64 KiB
  616 against 620; fixed 1 MiB on netem 10 ms 482 against 444 (48 against 49). Against
  a control of the same source with step() fixed at 2 (5 rounds): 1 MiB 610 against 594 (995 against 1,005 wall),
  64 KiB 582 against 585 (985 against 1,001): HEAD's wall lead was host and layout noise.
- Tried, not landed: credit updates owed one ACK (not every packet). 4 MiB rows 4,032 ACK frames, but on 5% loss over
  100 ms 8 server probes a run and 7.8% longer transfers.

## Next

1. A connection whose turn passes its round trip: 60 Hz over 100 Mbit/s and 2 ms moves 7% of the link (29 KB peak
   flight), on HEAD too.
2. BBR's turn (one batch in three), on the two-way fixture.
