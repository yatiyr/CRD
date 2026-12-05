# 2026-12-05: NET-PATH, a probe timeout's backoff reset only by an ack-eliciting packet's acknowledgement

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch two of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here; no cloud machine. **CI:** nothing to fix:
47460233964 has no failed job (win-asan shard 2 still running).

**The four reds of the held written-ACK rule** ([last note](2026-12-05-net-path-ack-every-packet.md)), read against
HEAD's values (HEAD, then the arm):

- - **Multipath ACK path (4 moves where 2, with the arm only): a defect, fixed.** Traced: the server's ACK-only packet
  37, sent at 2,140 ms just before its path went dark toward the client, was acknowledged at 2,296 ms on the client's
  once-a-round-trip ride. `QuicRecovery::on_ack` reset the path's probe count on any newly acknowledged packet (RFC 9002
  section 6.2.1), so the dark path read as carrying and the PATH_ACKs went back into it. The backoff now resets only
  when an ack-eliciting packet (or a spurious loss of one) is newly acknowledged: such a packet's acknowledgement is due
  within max_ack_delay, an ACK-only packet's may wait any time. HEAD's every-packet ACK had hidden it.
- **Executor row (jittered 90% of exact): the exact baseline's step moved.** A window sweep in packet steps (both
  engines carry the fix): HEAD's exact rate drops from 110.97 to 107.59 MB/s between 771,328 and 772,800 bytes, the
  arm's from 111.11 to 107.75 between 775,744 and 778,688; the step moved about 5 KB, the ACK frames a window no
  longer carries (170 ACK frames in 23,492 datagrams against 21,999 in 23,668). Jittered stays 97.5 to 100.8 on HEAD
  and 99.0 to 100.9 on the arm (one 112.4). HEAD's own ratio falls to 0.889 and 0.893 at 8 and 4 packets less.
- **ACK-frequency 200 ms row (asking 98% of plain):** off 1,059,564 to 1,073,031 bytes a second, on 1,064,144 to
  1,048,988. Not yet read to a cause.
- **SCReAM handover (aware 31,250 bytes past blind):** seed 0 blind 2,172,511 to 2,224,922, aware 2,247,830 to
  2,236,359; systematic over seeds. Not yet read to a cause.

**Landed:** the reset rule, `test_quic_recovery.cpp`'s new case (an ACK-only packet's acknowledgement keeps the
backoff and the timer, the probe's resets it), the recovery fuzz model's oracle on every ACK, and the input libFuzzer
found against the old rule as a corpus seed. Teeth: with the old rule the case fails twice and libFuzzer stops on the
oracle within 120 s; the seed replays clean with the fix. Proof: 1,291 of 1,299 cases (8 skipped), `[.netns]` 11,
19 guards, both corpus replays, the recovery libFuzzer 427,411 runs (seed 43), ngtcp2, picoquic and msquic interop.

**Held:** the written rule stays in `~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v2-pto-and-trace.diff`
(with the sweep's instrumentation). The executor check is not changed this batch.

## Next

1. CI: 47460233964 at my last read had only win-asan shard 2 running; ARM64, clang-cl, win-debug and win-release (the
   `WSASendMsg` gather) passed. It ran no TSan (the ring case), hosted public-checks (the board check's time) or
   win-debug-scalar (the DX12 curve case): read those in the first run holding them, and the first run holding this
   commit. LLVM 22 tidy is clean on the three changed sources.
2. Rotation batch (two bulk-gap batches ran): the startup-loss chain, carried whole as in the receive-buffer note's
   item 3; the split link's wall rate.
3. Bulk gap: the written rule's two unread reds to a cause (the asking row's transfer size nudged on both engines, the
   SCReAM aware run's after-bytes per handover phase); the executor check as a fixed window sweep at 90%, shown red on
   version 10; then the flag deleted, the lost-report case reshaped, the second 1 MiB run, a lossy netem row and the
   split row; then `pace` if still above 3% of the client. Jittered hosts sit about 8% under exact on HEAD too. The
   saved arm no longer applies: drop its PTO hunk (on main) and keep `Log::carry()`'s `eliciting`, which the new
   oracle reads, when its fuzz hunk deletes the `carried` model.
4. ACK_FREQUENCY default: the five asking failures, the grid's `ack_every` arm, a release round with
   `--ack-frequency`, the CPU clause against msquic's ACK rate.
