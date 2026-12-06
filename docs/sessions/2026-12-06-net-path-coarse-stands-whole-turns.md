# 2026-12-06: NET-PATH, a 60 Hz host's stands come in whole turns

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), version 13's regression (the
[licence-step cross](2026-12-06-net-path-licence-step-cross.md)'s Next 2). User decision (2026-11-01): "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed.**
**CI:** nothing to fix: 47639041061 has one job running, none failed; 47668094613 and 47651431097 wait in preflight;
47683141978 was cancelled; 3318004bf has no run of its own yet (47684747799, 9d735701a, is pending).

**Run.** The cross's binary (`build/track-c-span-reading-trace.diff`, unchanged) on the 60 Hz exact and 5% jittered
served rows (100 Mbit/s, 1 ms each way, 1 MiB, 512 KiB buffer = 41.9 ms) under HEAD, H and S x H with `CRD_TRACE`,
`CRD_ROUNDS` and `CRD_TURNS`. Every row reproduced the cross to the digit (114, 177, 177; 138, 220, 367 drops).
Traces: `build/{none,H,SH}-16666667,12500000,1048576,1000000,{0,0,1,5}.txt`.

**What the instants show.**
- A 60 Hz head over the base reads in whole turns: on the exact row 0 or 16.667 ms, never between; on the jittered
  row 0.6 to 3.1 ms (the jitter) or 16.8 to 20.0 ms. With 1 ms paths against a 16.7 ms turn, no wait crosses a turn
  without a queue, so a stand there is a queue of a turn or more, not a wait.
- The instants read the link at every busy turn whether a head stood or not (207,552 to 209,024 bytes against the
  link's 208,333 a turn), but stands come one to four turns at a time with sub-turn queues between, so the eight
  consecutive counted turns never fill before the overflow: no drain is published before the first loss on either row
  (HEAD's first, 206,066, at 3.042 s on the jittered row, after the loss at 2.992 s).
- H's exact-row cost is H's own credit stall: its judged pace fell to half steps at 1.937 s, the next update came
  67 ms later, and the sender sat on zero stream credit three turns running (1.971 to 2.004 s, trains of 20,500, 11,776
  and 50,048 bytes); from 2.087 s credit came every turn and the 259,072-byte trains (208,333 drained) overflowed
  134 ms earlier than HEAD's (2.254 against 2.388 s; 177 drops against 114). HEAD sat on zero credit at 1.937, 2.021
  and 2.038 s too. Both lose to the cap doubling past the link with no lesson; neither is a measured gain.
- S's jittered miss: after the loss heads stand 16.8 to 19.2 ms over the base, under S's 41.7 ms bar (the whole
  buffer), so no lesson comes and the cap stays above the link (two more reductions, 367 drops); HEAD's half-turn stand
  learns 204,608 there, at the link (the stand is true on this row, unlike the jittered 1 ms rows' 80,960).

**Causes, measured.** (1) The drain's count of eight consecutive standing turns is the late part on a coarse host,
not the stand test: the bytes are right at every busy instant. (2) S's licence is scoped wider than its cause: a
wait crosses a turn only where the path's delay sits near a whole number of turns (the 1 ms host's 1 ms paths), so the
latch must follow that, not the jitter alone. (3) H's 60 Hz cost is its pace judgment's first half-step fall.

Tree restored; release tree rebuilt from HEAD; the executor case passes (3,521,320 assertions).

## Next

1. CI: 47639041061's last job, 47668094613's macOS lane (the kqueue set's first run), 47651431097, this push's run.
2. Regression, rule and bounds committed first (60 Hz exact at most HEAD's 114 drops, the 50 us host's 70 the
   target; jittered 138): a drain published from busy turns on a host whose stands are whole turns (the count's
   consecutive-stand rule), S's latch scoped to a wait that can cross a turn, and H's first half-step fall at 60 Hz.
3. Rotation after it: ACK_FREQUENCY on by default with its four connection tests, then the coarse host's fair share.
   Every other carried item is the row's dated Remaining (2026-12-06).
