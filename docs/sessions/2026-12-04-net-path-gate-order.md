# 2026-12-04: NET-PATH, the send gates asked in cost order

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Remaining item "crd-net's bulk path brought to msquic's cost". User
decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC
(WSL2 linux-gcc-release and linux-gcc-debug); no cloud machine. **CI first:** run 47228154795 (389d2147): its jobs
endpoint still answers HTTP 502; its commit's check runs show 9 jobs passed, 23 unfinished and none failed. The
win-asan shards are unread, so the fine-wait figure and the LEO case times stay open.

## The per-train ceiling, measured first

- A throwaway continuation (not committed) skipped every gate after a train's first datagram but `marking`,
  `gate_data` and `datagram_limit`: both ends 731 and 736 MiB per CPU-second against HEAD's 669 and 674 (interleaved,
  5 rounds, both orders). Skipping only the pre-work (`pull_crypto`, `issue_local_ids`, `choose_ack_slot`, the slot
  turn, `send_path_frames`): 694 and 690 against 672 and 673.
- Profiled whole (1 GiB, user samples), the continuation's client took 6,198 samples against 6,396: the skipped
  gates' own symbols fell by about 330 while `gate_data` and `refreshable` rose by 134 as inlining moved. It also
  received 15,279 messages against 16,407: most of the board's +9% is the sender's changed timing (fewer ACKs), not
  user time saved per datagram.
- So the train's user-time ceiling is about 3% of the client; its remaining hazards (per-datagram ECN, canary size,
  ACK slot, storage) cost more proof than that pays. Not built.

## Landed (exact by construction)

- `QuicPathMtu::probe_due(now)`: false only where `probe()` names no size and changes no state, for either `busy`.
  `send_path_probe` asks it first; every check it used to reach first only reads state.
- `has_content` asks data waiting with its window open first; the ACK, probe, validation, observation and refresh
  terms only read state, so their order is cost alone, and the full-storage branch computes validation only there.
- One binary, a temporary environment switch between old and new order (not committed), interleaved, 5 rounds:
  1 MiB windows 690 against 676 and 696 against 675 MiB per CPU-second (medians 679/664, 687/672; client 1,189/1,143
  and 1,216/1,138). Fixed 64 KiB windows 452/448 and 452/450, wall 720/717 and 712/712: no loss.
- Test "where no probe is due, probe() names none and changes nothing": 64 seeded walks of 400 steps through every
  `QuicPathMtu` entry, time jumps past the raise timer; a byte copy probed with both `busy` values must name 0 and stay
  byte-equal. Its tooth: `probe_due` without the raise term fails it (lines 299 and 300).

## Next

1. CI: read 47228154795's win-asan shards (the fine-wait figure) and the first finished run containing 1445af13 (LEO
   learned case times); then the first run containing this batch's commit (MSVC, ARM64: `probe_due`, the test).
2. The bulk gap's server half: the ACK rate (16 against 9 ACK datagrams a MiB) and the idle rule.
