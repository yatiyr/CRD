# 2026-12-06: NET-PATH, a drain sample's provenance held against the lessons the exact rows keep

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the regression (Next 2 of the
[version 16 note](2026-12-06-net-path-sub-train-past-waits.md)). User decision (2026-11-01): "I WANT NET DONE PROPERLY
AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 linux-gcc-release; no cloud machine. **No engine code landed;
version 13's regression is still live on main.** **CI:** nothing to fix: 47639041061 (macOS) and 47643686865 are
queued, 47635552720 has 4 jobs running and none failed, 47647359664 (version 16) is pending.

**Arms off, first:** the stamp diff ported onto version 16 (stamping and the answer time now opt-in) reads HEAD on
all 19 rows: jittered 1 ms host 91.8, 90.4, 82.1, 81.8 MB/s (2 ms fits, 2 ms 1 MiB, 3 ms fits, 3 ms 1 MiB), 1 ms
118.9 and 117.3; served 500 us first slow start 132, unserved 47, 750 us 186 and 130, the 50 us host 194.

**Where the stamped misses fall:** socket-stamped (with the answer time) the four jittered rows drop nothing: their
misses are rate alone (87.7, 87.8, 90.4, 80.2; arm N 99.5, 102.2, 95.6, 83.9; the earlier 65, 50 and 48 drops did
not reproduce). Stamps move version 16's rows: arm N takes served 500 us from 132 to 207, the 750 us host to 97.0 MB/s.

**Provenance, offline** (`build/prov16.py` over HEAD's traces): a sample's instants span its trains' sending turns
plus the queue they added. Where trains outran the link the instants span 3 to 4 turns more (750 us 3, served 500 us
2 then 4); everywhere else 2.09 turns or less (one turn of wait at each end). The 2 ms lesson's sample (80,960) read
1.04: six of its nine turns sent one train (64,768) the link kept up with.

**Arm P** (only a sample whose instants span half a turn past both ends' waits more than its sending, 2.5 turns,
sets a drain above a quantum; any other only raises one). Prediction, written first: the coarse rows unchanged, the
jittered 2 and 3 ms rows lose their lessons. Met: 750 us, 500 us and 50 us rows identical; jittered 98.2, 99.6,
113.4, 106.9 (drops 69, 69, 0, 0). But every lesson the exact rows and the 1 ms path keep comes from such a sample:
2 ms fits 111.7 to 103.3, 2 ms 1 MiB 117.3 to 106.1, 1 ms jittered fits 118.9 to 104.0, 1 ms fits 108.8 to 105.3.
Held. The kept 1 ms lesson read 107,824 from instants that each acknowledged about 1.5 half-train turns: ACK
bunching, not the link. Held diff: `build/track-c-drain-provenance-held.diff` (stamp arms, arm P, `CRD_TRACE_ROW=T750s`).

## Next

1. CI: 47639041061's macOS lane (crd-net's first tests on Apple Clang; the fine-wait times), then 47635552720 and
   the first run holding a48f31604 (version 16). Fix every red first.
2. The regression: a drain that is the link's rate over instants of either provenance (acknowledged bytes over the
   proven-busy span, not a mean per instant), so the exact and 1 ms rows keep a lesson the jittered rows do not
   take; then the turn-wait bound for a peer without the extension (it also bounds version 16 for a coarser peer).
3. Rotation (next slot: an item with no batch since 2026-12-03, e.g. ACK_FREQUENCY on by default with its four
   connection tests), then the startup chain's items (the version 13 note's Next 3).
4. macOS, once green: the stream host's ready set on kqueue; an entry of no interest woken by its hang-up.
5. Carried: the growth rule; the frame-host note's Next 3; the version 14 guard note's Next 2-4; the coarse share's
   host interleave; the random-loss 1% row and 0.01% rounds; BBR (one in three, the replay's 225 KB Startup).
