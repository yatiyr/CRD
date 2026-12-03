# 2026-12-03: NET-PATH, a canary PING for datagram-only flows

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's first follow-up (the sparse fall). User decision on
record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC (WSL2
linux-gcc-release, -debug, -public-checks, linux-clang-fuzz; win-debug's compile database for tidy); no cloud machine.
**CI first:** 47053544810 (38fdab6c5) failed clang-tidy: three function-local `constexpr` named `kX`; lower-cased in
f46a0566, pushed alone.

## Landed

- `put_owed_ping`: a canary owed while only DATAGRAM frames too large for 1200 bytes wait (they never split) goes as a
  PING. Before, the canary's floor held every datagram until a probe timeout fired.
- `QuicRecovery::on_timeout`: a probe timeout served late counts as on time (its space's newest ack-eliciting packet a
  period before it), so it probes once; on time, nothing changes. Counting from the packet, a timer served 5 s late
  fired four more at once. (82174530 first restarted the timeout at the fire and drained every due timer in one call;
  that delayed the next timeout of a probe that could not leave and fired a timeout before the retransmissions a loss
  timeout queues, so the follow-up commit narrowed it to this.)
- Tests: datagrams alone, a pause past a probe timeout, then one every 30 ms: found 219 ms after they resume, never more
  than one queued; a late timeout in the Handshake and Application spaces. The recovery fuzz target requires that a
  timeout served again at once never probes the same space (a refire after a backoff reset or an RTT drop stays RFC
  9002's; libFuzzer found both against a first, stricter oracle).
- Teeth: without the PING, 348 ms and six datagrams held; without the late rule, the late-timeout case fails and
  libFuzzer fails the oracle within 128 runs.
- Probe timeouts per case over 751 QUIC cases: 1,518 on main, 1,506 now. Four moved (hostile datagrams 40 to 42, lossy
  streams 26 to 24, the skewed-clock handover 179 to 166, LEO 245 to 243): timers armed already past, cause not traced
  per case. The PMTU cases' counts and fall times are unchanged.

## Measured and parked: RFC 6298's restart point

- Timing the Application spaces from the earlier of the newest packet and the restart point (a send into an empty
  flight, an acknowledgement of an ack-eliciting packet) found datagrams alone over a fallen path in 315 ms.
- It fired 135 more timeouts over the same cases (1,641 against 1,506, 26 cases), loss-free arms too; a pending timeout
  holds datagrams to 1200 bytes. In the ACK-frequency case the receiver's sparse packets wait on acknowledgements
  queued behind the reverse bulk data (100 ms); the storage-growth and ACK-only cases' fires are not traced.

## Evidence

- crd-net-tests release 1,270 cases, 1,262 pass, 8 Windows skips; `[.datagram-sweep]` 0 of 400; the 49 `crd-fuzz-net`,
  `crd-check` and `crd-no-` replays and guards pass; libFuzzer 200 to 240 s from the corpora into scratch directories:
  quic-recovery 80,033 runs, quic-connection 8,443, no artifact. LLVM 22 tidy clean on the 11 changed sources.
- Interop: on 82174530 ngtcp2 failed one of 180 in the first of five full runs (a client migration over 2% loss ended
  on its first socket), 180 of 180 in the other four, the case 24 of 24 alone; on the final code ngtcp2, picoquic and
  msquic CTests pass.

## Next

1. ngtcp2's migration case: its base rate on main's peer against this one (full runs), traced if it recurs.
2. The sparse fall without the parked rule's extra timeouts, from traces of the storage-growth and ACK-only fires.
