# 2026-12-03: NET-PATH, the per-packet PRF hash taken off the send path

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (the
client profile at 1 MiB windows the last notes named). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2 linux-gcc-release, -debug, -public-checks,
linux-clang-fuzz; win-debug); no cloud machine.

## Cause

- A perf profile of the client (1 GiB, 1 MiB windows) shows SipHash at 1.58% of its samples. All of it comes from
  `write_packet`, which hashed one PRF output per packet: bit 0 was the greased QUIC bit and the bits above it gave a
  skip distance. Since 9bfa44e8, a skip distance is drawn only about once per congestion window.

## Landed

- `QuicConnection::entropy_at(input)` is the PRF at one input. Each packet still takes the next counter value, so every
  other reader of the stream sees the same outputs, but that value is hashed only when the packet draws a skip
  distance (with the same bits as before).
- `grease_draw()` takes the QUIC bits from a stream of their own: inputs with the top bit set, never a counter value.
  It spends one output 64 packets at a time, and draws only toward a peer that sent grease_quic_bit. The bit cannot
  tell an observer anything about a skip distance.
- The independence test also checks that each bit is fresh: a packet's bit matches the one 64 packets back about half
  the time. Teeth: a pool that never refills repeats 2,918 of 2,918 and fails.

## Evidence

- Profile: SipHash 1.58% against 0.09% of the client's samples.
- Board, two binaries, interleaved over 5 rounds, run twice with the arms swapped (new against HEAD, MiB per
  CPU-second both ends):
  - 1 MiB windows: 652 against 638 and 666 against 658; the client alone 1,162 against 1,104 and 1,165 against 1,113,
    the server alone 1,486 against 1,511 and 1,554 against 1,611 (-1.7% and -3.5%, one run past 2%, while the change
    only removes work from its ACK packets). Both ends is the gate, and it holds in both runs.
  - Fixed 64 KiB: 431 against 430 and 441 against 436.
- Neutral: every release case ran alone against HEAD's binary, and 1,262 of 1,273 match to the assertion. The other 11
  are the 8 Windows skips and the 3 cases that already vary between HEAD runs.
- crd-net-tests debug: 1,273 cases, 1,265 pass, 8 skips. The 52 net and wire fuzz replay, `crd-check` and `crd-no-`
  CTests pass; LLVM 22 tidy is clean on `fuzz_quic_pmtu.cpp` too.
  libFuzzer ran quic-connection for 240 s into a scratch directory: 9,190 runs, no artifact. LLVM 22 tidy is clean on
  the 3 files. The ngtcp2, picoquic and msquic interop CTests pass. MSVC win-debug builds crd-net-tests with no
  warning and passes the changed case.
- Not landed: a first variant drew everything afresh. It put two seeded cases just past their bounds: the PMTU fall
  toward one end was found in 110.3 ms against 110, and Prague's queue through the L4S step peaked at 4,092 bytes
  against 4,000 (two 1 ms steps). Neither bound was moved.

## Next

1. Whether those two bounds hold over the fixture's other seeds on HEAD. They are tight against a single seeded
   trajectory; if HEAD fails them on other seeds, the bounds need restating from their mechanism.
2. The bulk gap against msquic: the client's next per-packet cost (this batch's profiles: write_packet's own 7.0%,
   write_streams 4.4%, QuicHost::on_timers 2.7%).
