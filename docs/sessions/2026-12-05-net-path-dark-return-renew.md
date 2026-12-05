# 2026-12-05: NET-PATH, a multipath path back from the dark renews its estimate

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk-gap batch one of two (the byte-paced step). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Everything ran on this PC
(WSL2 linux-gcc-release, linux-gcc-debug and linux-clang-fuzz); no cloud machine. **CI:** nothing to fix:
47493660669 has no failed job (win-asan 2/2 still running); 47510340585 is pending; the runs since are cancelled.

**The step's multipath red, traced.** The case's 16 KiB window is fixed, so only the step changes. In run 2 the
returned path moved 7 packets (HEAD: 22). The ACK that ends its probe timeouts acknowledges packet 109, sent just
before the dark, 3,313 ms late with a reported delay of 3,254 ms. RFC 9002 section 5.3 caps the delay at
max_ack_delay and counts the rest as path delay ("loss of previous acknowledgments"): smoothed RTT 40 to 469 ms, so
`LowestRtt` gave the path only spill. Skipping that sample (env-gated, not landed: it breaks the RFC's rule) gave 88
to 104 packets under both steps, which proves the cause.

**Landed.** An ACK frame that ends a slot's probe timeouts with a held sample (reported delay past max_ack_delay,
`QuicAckOutcome::rtt_held`) while another path is live (`owe_return_refresh()`) owes the refresh's two PINGs at once
and calls `QuicRecovery::renew_rtt(slot)`: the first sample of a packet the
slot sends from then on renews its smoothed RTT and variance (`renew_from`; the clamp is unchanged). PINGs alone did
not do it: the next packet, no refresh packet, was the largest acknowledged. Returned share over the four runs: HEAD
42/110/22/33, the arm 32/80/7/55; with the change, before the gate below, 105/117/98/95 and 103/105/107/116, both
paths at 40 ms; gated, every run passes 64.

**Tests.** A recovery case with the trace's numbers: 446 ms held; a packet sent before `renew_rtt` is still an
average's step; the next renews to 40/20 ms; a later 100 ms rise is learned as an average; unopened slots are
ignored. The dark case now asserts more than 64 returned packets (was 16) and a returned srtt within an
eighth of the live one; without the fix both fail (45.9 against a 45.0 ms bound). A new case pins the gate: a
tail loss whose probe is acknowledged on time owes no refresh, its sample an average's step (ungated: a refresh).
`fuzz_quic_recovery` gains a renew operation (nothing changes until a later packet's sample renews) and the `server-application-renewed` seed.
Evidence on the final tree: linux-gcc-debug 1,308 cases pass (8 skipped), 11 `[.netns]`, CTest's 20 guards and the
recovery corpus; release `[net-path]` and `[recovery]` 442 pass; libFuzzer 300 s on recovery and connection before the
gate (376,522 and 13,175 runs) and 120 s on recovery after it (179,697) found nothing; clang-tidy clean.

**Byte-paced step, still held.** No CHECK fails on the executor case under HEAD, the arm or the arm with doubling
split off; the numbers fall. At 1 MiB HEAD's 128 and 53 drops are all train-probe losses with no reduction: credit
held the flight under the queue. The arm takes 1 to 3 reductions at 116.2 and 112.8 MB/s, against the credit-free
119.0 and 116.6. On 60 Hz row 2 both rules take 83 eighth steps, yet first-slow-start drops go 107 to 230: open.

## Next

1. CI: 47493660669's win-asan 2/2; 47510340585 and the first run holding this push (MSVC, ARM64, ASan, TSan,
   win-tidy on the new cases); the ring case on TSan; the board check's time on public-checks; win-debug-scalar's DX12.
2. Bulk gap (batch two): trace the 60 Hz row 2 drops, then the 1 MiB arm's gap to the credit-free rows, then land the
   step with its unit cases and `fuzz_quic_stream`; then the asking row, `lowered >= 2`, SCReAM, the held writer.
3. Rotation after it: the startup chain's item 4. BBR (one in three): Startup at or under 225 KB on the replay
   with its rate floor and the 25/60 shape at 94%, then the real rows 5 of 5, 180 interop rows twice, the bound lifted.
4. Carried: the dark path's 1.43 s from return to clear (probe backoff); the client's system time per call; the
   unbounded shape; a second 1 MiB run; the lossy netem and split rows; the 200 ms row's asks and room arm; the
   jittered-host gap; SCReAM's seed 2; the `WSAPoll` tail; timer cost and wake latency; the tail drop's undo;
   ACK_FREQUENCY on by default; macOS waits; a coarse host's fair share; single-datagram loss.
