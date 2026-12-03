# 2026-12-03: NET-PATH, acknowledging as a peer's ACK_FREQUENCY asks (the receiving half)

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost" (its ACK
rate). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran
on this PC (WSL2 linux-gcc-debug, -release, -public-checks, linux-clang-fuzz); no cloud machine. **CI first:** nothing
to fix: 46967898427 has no failed job (linux-gcc-debug still running), 47001523154 (9ec54859) is pending.

## Measured first (1 GiB, 64 KiB windows, one run each)

- Syscalls, counted by an `LD_PRELOAD` shim: crd-net's client makes 17.6 thousand `sendmmsg` and 31 `ppoll` a GiB
  (io_uring receives without a syscall); msquic's 19.1 thousand `sendmsg`, 12.9 thousand `recvmmsg` and 4.1 thousand
  `epoll_wait`. The client's system time (0.18 to 0.30 s against 0.10 to 0.13) is not its syscall count.
- The server sleeps once per received train and sends one ACK per wake: 17.1 thousand `ppoll`, 12.7 to 14.0 thousand
  voluntary switches against msquic's 3.3 to 3.8 thousand, 17.6 against 9.7 thousand ACK datagrams.
- Flat profiles in seconds: memmove 0.054 s in both clients and the AEAD about 0.18 s in both; the gap is crd-net's
  own per-packet code (0.65 against 0.42 s outside the AEAD).

## Landed: draft-ietf-quic-ack-frequency-14, receiving (design S79), off by default

- Draft -14 read in full (45,428 bytes, SHA-256 `aed59e2a6fd2355473851564a9ad70df0ebf945721e8692294534661b81b7dc6`);
  its codepoints are provisional in the IANA QUIC registries (checked the same day). It expired on 2026-08-09
  awaiting its write-up, so `quic.ack-frequency` stays watched, as `cc.prague` is, now with codepoints and evidence.
- `QuicConnectionConfig::ack_frequency` sends `min_ack_delay` 1 ms and follows ACK_FREQUENCY and IMMEDIATE_ACK
  (`QuicAckRule`: threshold, delay, section 6.2's reordering test, CE runs, the idle rule); every refusal closes.
- Why off: on picoquic_interop.py's 4 MiB L4S relay rows (Cerid's Prague client) Cerid took picoquic's step for a
  classic AQM in 4 of 6 runs with the frames obeyed, 4 of 6 with them read but not obeyed, 0 of 6 without the
  parameter; its own queue rose to 2.0 ms. picoquic's frames.c spaces its own ACKs only while the extension is not
  negotiated (read, not yet counted). The option turns on once those rows pass with it.
- Every packet acknowledged at least once (section 6): a packet whose range fills the 32 the tracker holds owes its ACK
  at once (RFC 9000's rule already did for any new range).
- Tests: the draft's tables 1 and 2 to the packet, both frames and the parameter byte for byte, every refusal over a
  real server. Teeth: dropping the tracker's floor fails 1 case; a threshold reached, not exceeded, fails 7.
- Unchanged with the option off (HEAD's wire): the 400 grid rows; 1,230 of 1,250 shared release cases to the
  assertion. The rest are 8 extended tests, the Windows-only skips and 4 cases whose counts vary at HEAD too (the
  0-RTT-after-Retry case gave 18,589, 18,569 and 18,588 in three HEAD runs; QMux's 2,100,475 and 2,100,515).
- Whole crd-net-tests debug: 1,260 cases, all pass; the 19 `crd-check`/`crd-no-` guards and four fuzz replays (gcc
  and clang) pass. libFuzzer: quic-codec 2.25 million runs in 192 s; quic-recovery 267 thousand in 170 s (rule,
  IMMEDIATE_ACK and the full-ranges oracle; no committed corpus entry uses the repurposed bits); quic-connection
  20,229 in 170 s (the option on under byte 0's bit 6 in the raw-frame modes only, so the 25 adopted scripted
  findings with bit 6 keep their handshake bytes; seed `frames-ack-frequency`); no artifact. LLVM 22 tidy clean on
  the 16 changed sources. QMux still refuses both frames (FRAME_ENCODING_ERROR, its corpus replays).
- Interop with the option on: msquic 10 of 10 three times, asking a Cerid server for 45 to 47 packets an ACK on bulk
  loopback cases, now asserted; ngtcp2 180 of 180 (it implements none of the draft). Off: picoquic 50 of 50.

## Next

1. Count picoquic's ACK cadence toward Cerid with and without the parameter on those rows, to confirm the mechanism.
2. The asking half (section 7's PTO, a threshold and delay from the window and smoothed RTT, IMMEDIATE_ACK on probes
   and before idle; the idle rule's floor before the 60 Hz rows), then the default on.
