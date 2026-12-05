# 2026-12-05: NET-PATH, no IMMEDIATE_ACK for data the peer's credit holds; the starved-peer window still held

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release, linux-gcc-debug,
linux-clang-fuzz); no cloud machine. **CI:** nothing to fix: 47478713343 has no failed job (15 running).

**Counted first.** The held window arm, with per-site counters, on the asking case (old rule, arm; each also with
the trigger below). On the 200 ms row with asking, every IMMEDIATE_ACK came from the "last data" site (51 old, 73
arm). The probe, migration and nothing-in-flight sites never fired. The server's credit updates barely moved (47 to
48 MAX_STREAM_DATA, 3 MAX_DATA). The added server ACKs were ACK-only packets (669 to 726), not ACKs riding updates
(49 to 51). On the other rows the arm moved the plain 50 ms row by 5 B/s and one ACK, and the trigger below
alone moved nothing.

**Fix (landed).** Section 8.1.1 asks for an IMMEDIATE_ACK "if no further data is buffered to be sent". The sender
also sent one when the peer's credit stopped it with data still buffered, where an ACK frees nothing.
`QuicStreamSet::has_unsent` (a routed stream with lost, unsent or FIN data, credit or not) now keeps it out. 200 ms
row on HEAD: IMMEDIATE_ACKs 51 to 25, server ACKs 721 to 704, goodput 1,064,144 to 1,064,127 B/s; the lossy 200 ms
row and the 50 ms and 4 ms rows are unchanged to the byte.

**Proof.** A new `[ack-frequency]` case on a 64 KiB window: half a window sent asks; a window and a half stopped by
credit adds only the after-idle ask (HEAD adds 2: red); the read's update and the last data add 2. The stream-set case
checks `has_unsent` empty, held by credit, on and off a pinned route, all sent, and lost. linux-gcc-debug
crd-net-tests 1,301 cases (41,105,498 assertions) and the netns cases pass, 19 guards pass, the quic-connection and
quic-stream-set corpora replay clean, and libFuzzer ran 300 s on quic-connection clean (13,215 runs, seed 47). `fuzz_quic_stream_set` gains the oracle
(ready data or a STREAM frame implies `has_unsent`): corpus clean, 853,862 runs in 300 s clean. win-debug runs the
three changed cases green, and the pinned clang-tidy 22.1.8 reads the four changed sources clean.

**Starved-peer window (still held).** It gets teeth: the stream-set continuation now answers after a slow read
(`now += 4 RTT`), red on the old rule and green on the arm, and the receive-window cases pass. The asking check stays
red with the fix (778 against the 754 allowed; IMMEDIATE_ACKs 62, none at a credit-held end). Inferred, not yet
counted: its sender's 1 MiB send buffer is as large as the window, so with credit arriving earlier unacknowledged
data fills the buffer, and those ends rightly ask. The check is not relaxed.

Arms: `~/cerid-track-c-build/arms/2026-12-05-window-starved-peer-v2.diff` (applies on this commit) and
`2026-12-05-window-starved-peer-v2-and-ia-sites.diff` (with the per-site counters).

## Next

1. CI: 47478713343's running jobs; in the first run that holds them, the ring case on TSan, the board check's time on
   hosted public-checks, and win-debug-scalar's DX12 curve case.
2. Rotation batch, the other-item turn (the last one went to the startup-loss chain): the Windows poll set's short
   waits, else the macOS sub-millisecond waits, a coarse host's fair share, the single-datagram-loss response.
3. Bulk gap, next pair: the starved arm's send-buffer-limited ends counted apart (or a send buffer above the window),
   the unbounded shape's counts, the fewest follow-ups per block that clear the stall; then the written ACK rule
   (flag deleted, lost-report case reshaped with teeth, the design doc's 5 to 8% re-measured), the second 1 MiB run,
   a lossy netem row and the split row; `pace` only above 3% of the client.
4. Carried: the startup-loss chain's next turn (750 us and 500 us hosts' first slow start), BBR within its
   one-in-three rule, the jittered-host gap, and SCReAM's seed 2 rows on HEAD.
