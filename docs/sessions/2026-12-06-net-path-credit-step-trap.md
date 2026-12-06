# 2026-12-06: NET-PATH, the receive window's step demoted by the stall it causes

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[turn-ends note](2026-12-06-net-path-turn-ends-credit-stalls.md)'s Next 2). User decisions (2026-11-01): "approve the
downloads we need to do everything properly, I will contect a lawyer later!" and "I WANT NET DONE PROPERLY AND GOLD
STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **CI:** nothing to read: 47668094613 and
47667509389 are still queued, 47669633977 was cancelled.

**Read from the held turn-ends trace (3 ms fits, jittered, cap pinned at 125,000).** The receiver's stream updates
run a cycle of about 14 ms: three eighth steps about 2 ms apart, one eighth that takes 4 to 5 ms (past half a round
trip), so `QuicReceiveWindow` drops to half steps, the next update waits for half the window (637 KB), and the
sender, 871 KB in flight under the 1,274,240-byte window, runs out of stream credit; its stall is the next slow
eighth. 24 demotions against the 23 credit stalls; 871 KB plus an eighth fits the window, plus a half does not.
The 1 MiB rows demote 1 to 6 times.

## Rule and prediction (committed before the run)

- Baselines first (held trace, no arm): demotions after the first promotion on the exact 1, 2 and 3 ms rows and on
  the unpinned jittered rows. Exact rows stay byte-identical only if they never demote after promoting.
- Diagnostic D8 (held switch, eighth steps at the maximum whatever the pace), 3 ms fits jittered at 125,000:
  predicted no send gap of 3 ms or more after the first 50 ms (HEAD at the same pin: 23) and at least 101.0 MB/s
  with 0 drops (HEAD at the pin: 95.0). If stalls remain, the step is not the lever and no demotion rule is designed.
- Gates for any landed rule, fixed from HEAD before an arm is read: the 4 MiB never-fills board equal to HEAD; the
  64 KiB 50 ms `paced_peer` case; the asking row's `server_acks * 4 <= off`; version 13's kept rows; a deterministic
  model of this row (1,274,240 window, 125 MB/s, 3 ms each way, at most 125,000 a 1 ms turn) that reproduces HEAD's
  cycle and fails on HEAD. Without that model the arm is held.
