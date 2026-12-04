# 2026-12-04: NET-PATH, the two LEO handover comparisons on every seed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path). Follow-up of the
[seed sweep](2026-12-04-net-path-seed-sweep.md): the two comparisons that failed on seeds they never ran.

**CI first:** nothing to read yet. Run 47228154795 (389d2147, after 5948b4bf) is still running with no failed job; its
win-asan shards have not finished. No other completed run on main has a failed job.

## Traced (win-release, temporary counters, not committed)

- **Learned schedule (BBR, handover every 2 s).** The case compared total cuts, but the authored run ends sooner and
  measures 8 handovers where the others measure 9. From 21 s on, the learned and skewed schedules covered every client
  datagram the handovers took on all four seeds, as the authored one does: 213 of 213, 210, 298 and 244. The leftover
  cuts come from queue overflow and BBR probing, and they vary by chance. Cuts per measured handover: authored 1.0 to
  2.0, blind 2.3 to 3.1, learned 1.1 to 2.3.
- **SCReAM through a spike.** The schedule's lead after the handover is 48 to 52 KB on every seed, about 40 ms of the
  link. SCReAM's drift rule (section 4.5.1) resets the base delay twice in every run, with or without the schedule: the
  40 ms queue stays above a quarter of its 60 ms target. In the aware run the second reset comes 0.57 to 0.68 s before
  the end, and its rate hold and overflows move that run's end by tens of ms. Seed 0 ends 5 ms later with the
  schedule; seeds 1 to 3 end 38 to 46 ms sooner. This is the draft's own behaviour, not a defect.

## Landed (test only; tests/foundation/net/test_quic_congestion.cpp)

- `LeoRun` adds counts from `measure_from_ns` on: kept losses, client datagrams taken and those the schedule covered. A
  learned schedule is watched while it is in force. `fewer_cuts_after` compares net cuts per measured handover.
- Learned case, every seed: the authored, learned and skewed runs cover every client datagram taken. The learned and
  skewed runs keep each one, and each is cut less often than the blind run. Over the four seeds the learned rate is
  at most the mean of the authored and blind rates: 64 over 36 and 58 over 34, against 46 over 32 and 99 over 36.
- SCReAM and GCC, every seed: a higher least target rate and at least 25 ms of the link read more after the handover.
  GCC also ends sooner on each seed (strict now). SCReAM ends sooner over the four seeds (57,353 against 57,476 ms).
  GCC's timestamp step runs on every seed too.

## Evidence

- win-release and win-debug: all 14 `[handover]` cases pass. In debug, the SCReAM case takes 100 s and the learned case
  168 s; the host was busy, since the 2 s case took 73 s against 42.9 s before. LLVM 22.1.8 tidy is clean, and
  clang-format and the Allman check pass on the changed lines.
- Teeth, each restored and rebuilt:
  - A covered loss still reaches congestion control (no return after `handover_loss`): `fewer_cuts_after` fails 11 of
    12 runs, the mean check 1 of 2, and the SCReAM and GCC after-bytes floor 4 of 8 runs.
  - A learned schedule covers no sends: the kept check fails 8 of 8 runs and the mean check 2 of 2.
  - Learned guards before the event cut to a quarter: the coverage check fails 2 of 8 runs.

## Next

1. Read run 47228154795's win-asan and Linux jobs. If a fine-wait case fails, read the host timer figure it prints.
2. NET-PATH's bulk gap against msquic: the sender's user time per packet.
