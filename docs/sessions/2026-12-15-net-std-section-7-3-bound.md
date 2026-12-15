# 2026-12-15: NET-STD, section 7.3's bound on fresh receive times

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Closes the item [PATH_ACK_RECEIVE_TIMESTAMPS](2026-12-15-net-std-path-ack-receive-timestamps.md)
named. Design: [S73](../design/network-foundation.md#receive-timestamps). Source: draft-ietf-quic-receive-ts-04
section 7.3 (the -04 move's copy).

- **CI:** nothing from this track. Every newly finished red in 49345283747 (21 jobs), 49356378314, 49370813573 and
  49361704803 fails only on the Sudan entry (`crd-check-registers`, `crd-comply-sanctions-import`,
  `crd-repository-tools`). Nothing was dispatched or cancelled.
- **Fresh times:** `IoLoop` reads its clock after each receive that returned datagrams and hands that batch on at it.
  Before, a turn sampled once before its receives, so a datagram arriving during the turn got an earlier time.
- **The bound:** bf62b2736's reader is back, per slot: the latest receive time less the least one-way delay is at most
  now, plus one unit and 1/1024 of the span. `QuicPeerReceiveTimes::refused()` says a frame was refused, and the new
  `timestamps_refused` counter counts it.
- **Defect in the old check:** -03's spread check has no allowance, so it refused an honest clean pair's reports on
  the committed connection corpus (the new no-refusal oracle fails under it). The cause is truncation: with one unit
  of allowance added, the same corpus passes.

## Evidence

- linux-gcc-release: full `crd-net-tests` passes (1577 cases, 8 skipped). linux-gcc-debug, win-clang-cl and win-debug
  (MSVC) build with no warning and pass the `[io-loop]`, `[receive-timestamps]`, `[recovery]`, `[multipath]` and
  `[quic-frame]` tags. LLVM 22.1.8 tidy is clean on the fourteen changed C++ files.
- New proofs: `[io-loop]` hands 20 datagrams arriving in three receives during one turn on at each batch's later time;
  the recovery and connection cases check `refused()` and the counter; the recovery fuzzer's model gives its own
  verdict on each report; the connection fuzzer's clean pair refuses nothing; the board's `--receive-timestamps` arm
  is in `crd-net-quic-board-check` (11.5 s with msquic, 30 passes of 30).
- Mutants, each caught: a per-turn time (20 checks); -03's check (5 checks, the connection corpus, and a recovery
  input a search found in 13 s, now in the corpus as `6a35f619…`); `refused()` never set (3 checks, the recovery
  corpus).
- libFuzzer search (300 s each, seed 7303): recovery 394,299 runs, connection 44,912 runs, nothing found. After the
  mutants, every tree was rebuilt from HEAD: all 41 `crd-fuzz-net-*` corpora replay clean (the new input included),
  and so do the three QUIC corpora on win-clang-cl. The debug lane's `crd-no-*` and `crd-check*` guards pass, except
  `crd-check-registers` (Sudan).
- Real loopback, 256 MiB, both ends asking for 32 timestamps, three runs each: 1 MiB windows timed about 63,000
  packets a run, fixed 64 KiB about 191,000, and no report was refused. The per-turn mutant refused none there either:
  on loopback a datagram rarely arrives between a turn's sample and its read. The loop test is that mutant's proof.
- Loopback board against 0eda9acfe (`quic_board.py --baseline`, 5 interleaved rounds), new/base:
  - MiB per CPU-second at 1 MiB windows, both ends (server, client): 849/856 (1992/2053, 1481/1470), 856/857
    (2023/2063, 1483/1465), and a third run 852/865 (2054/2063, 1455/1490);
  - the same row without offload, one receive per datagram, where a clock read a receive weighs most: 354/352;
  - fixed 64 KiB, both ends: 521/520 and 513/514;
  - KiB per held connection: 52.3/52.6 and 52.9/52.6.
  - No row loses more than 2% in two runs. The server column reads lower in all three 1 MiB runs (3.0, 1.9, 0.4%)
    and the client higher in two; the new read is about 20 clock reads a MiB (0.08% of a MiB's server CPU).

## Next

NET-REACH: TURN over TCP and TLS listeners.
