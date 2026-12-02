# 2026-12-02: NET-PATH, a window at its maximum told each eighth read at the doubling pace

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Design: [stream set](../design/network-foundation.md#quic-stream-set).
All runs on this PC (WSL2 linux-gcc-debug, -release, -public-checks and linux-clang-fuzz); no cloud machine. **CI
first:** nothing to fix: 46860208420 (9aa9eaba) has no failed job (seven still running); 46874504841 was cancelled.

## What landed

- `QuicReceiveWindow::step()`: updates are owed each half window read, or each eighth at the window's maximum while
  it is read at the pace that would double it (`take_update`'s rule, scaled to the step: half a window within two
  round trips, an eighth within half of one). A peer held by credit that sends no blocked frame no longer waits on
  half a window's lag; a reader slower than that pace keeps half steps.
- Two cases restated so they test their own claim, not the old cadence's lag (HEAD passes both):
  - the 1 ms-turn case: zero reductions and zero drops with a window the path holds (BDP plus queue), and with 1 MiB,
    which passes the path, the 1 ms host loses no more than a 50 us one. HEAD's 1 MiB zero was 50 drops at an 848 KB
    peak flight; with the step, 1 ms reads 3 reductions, 192 drops (peak 916 KB), 50 us 3 and 219, 250 us 5 and 410.
    Teeth: a coarse burst inflated fourfold drops 2,368 against 219.
  - the multipath spill case: the flood's credit covers it (a 16 KiB stream window spilled credit bursts: 1 where 16).
- No PMTU probe joins a flight while the controller is in a recovery period (Linux's TCP probes only in its Open
  state); with nothing in flight one may go (a gate on the period alone never let the lossy search case finish). With
  the step, the LEO handover case's 50 ms queue (5,710 drops in 3 s) took three 1472-byte probes and settled the path
  at 1471 after 12 probes; with the rule it reaches 1472 in 3 (HEAD: 1, by luck of timing).

## Evidence

- Unit: a paced peer (6,250 B/ms, 50 ms, 64 KiB at its maximum, never blocked) moves at least 85% of the window a round
  trip; HEAD's rule moves 36,283 B (55.4%). Exact steps both ways, back to half when the pace falls.
- 4 MiB windows at 1 Gbit/s, 2 ms, 512 KiB queue, 32 seeds (credit never binds): identical to HEAD (72 reductions,
  6,560 drops, 10,840 ms, 143,296 client ACK frames). The ungated eighth read 80, 7,304 and 524,088: each update made
  the sender carry an ACK in every packet until one reporting it was acknowledged.
- Tried, not landed: credit updates taken as not awaited (owed one ACK). The 4 MiB rows fell to 4,032 ACK frames and
  64 reductions, but on 5% loss over 100 ms a 64 KiB transfer drew 8 server probes a run and took 7.8% longer (331.9
  against 307.8 s over 24 seeds).
- 2% loss each way, 50 ms, 64 KiB fixed, 4 MiB, 16 seeds: 282.6 s against HEAD's 284.7.
- Board, interleaved with HEAD's build (CPU equal; wall moves 2-8% between runs on this shared host) (MiB per CPU-second, wall MiB/s): loopback 1 MiB 623 against 625 over 5 rounds
  (1,026 against 1,103; 3 rounds: 619 against 630, 1,051 against 1,069), ACK datagrams 17 against 14 per MiB; 64 KiB
  616 against 620 (1,015 against 1,055); fixed 1 MiB on netem 10 ms 482 against 444 (48 against 49), 16 against 19
  ACKs per MiB.
- crd-net-tests linux-gcc-debug: 1,231 cases, 1,843,524,767 assertions pass. libFuzzer (seed 20261204, 240 s, scratch directory):
  crd-fuzz-net-quic-stream 925,909 runs, -stream-set 690,227, clean; both corpora replay clean. New oracle: an update
  is owed once 1/step() was read, step 8 only at the maximum; seed `window-eighth-at-maximum` (seed-e2814b3969184811)
  fails a build whose updates ignore the step.
- linux-gcc-public-checks: the six interop CTests pass (QUIC against ngtcp2, picoquic and msquic, HTTP/3 against
  nghttp3 and quiche, `crd-net-quic-board-check`). LLVM 22 tidy (win-debug database) clean on the changed sources.
- The 4 MiB rows and the board ran before the probe rule, which changes only when a probe leaves in recovery.

## Found

- At 60 Hz over 100 Mbit/s and 2 ms the turn case moves 32 MiB in 39 s (7% of the link, a 29 KB peak flight) on HEAD
  too: the Remaining item of a connection whose turn passes its round trip.

## Next

1. That 60 Hz item, from this case's numbers.
2. BBR's turn (one batch in three), on the two-way fixture.
