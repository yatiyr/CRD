# 2026-12-04: NET-PATH, Prague's coarse-host drops split by phase, and three exact cuts in the send path

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [the sub-millisecond note](2026-12-04-net-path-prague-subms-turn.md)
and the bulk gap's per-packet body. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD
AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release, -relwithdebinfo, -debug, linux-clang-fuzz); no cloud machine.
**CI:** nothing to fix. 47342913403 (5ce9fdf1) has no failed job, with 20 jobs still running.

## Prague's drops at 100 Mbit/s, by phase (HEAD, the executor-served connection, 1 ms turns, 2 ms, 512 KiB queue)

| row | NewReno first / all | Prague first / all | window at first reduction |
|---|---|---|---|
| exact 1 ms | 90 / 90 | 177 / 178 | 688,416 against 910,320 |
| 1 ms, 5% early or late | 93 / 93 | 0 / 0 | 696,144 against none |

- Nearly every drop is in the first slow start, so "first" is the measure on both fixtures.
- A temporary trace of HyStart's rounds (not committed): NewReno's round minimum went 3, 4, 6, then 10 ms against 6,
  exactly the 4 ms rise, so it entered CSS at a 435 KB window before the queue filled. Prague's rounds rose 1 to 2 ms
  apart (its bursts, 14,720 then 29,440 bytes a turn against the 12,500 the link drains, grew its flight linearly
  while acknowledged bytes doubled its window), until one 21 ms round overflowed the queue in slow start.
- So 177 against 90 is HyStart met or missed, not a Prague-only defect: it is the carried item "the slow-start window
  held to the flight that burst leaves". NewReno's 90 sits on the 4 ms edge and is no reference.
- The jittered row is version 12's gate, now a test: Prague's first slow start drops no more than NewReno's (93).
  HEAD passes (0); the kept version 12 arm fails it, 203 against 93. The "more than a train a turn" check now runs only
  where the link drains 1.5 trains a turn (no 100 Mbit/s row can).

## Three exact cuts in the bulk send path (`write_packet` outside `seal`)

- `QuicStreamSet::data_frame` sized a STREAM header from `next(room)` and asked `next(room - header)` again. A smaller
  bound returns the first bytes of the larger one's chunk, so it now sends `QuicSendChunk::first(room - header)`.
- `write_quic_frame` finds the frame's wire type once, for both its size and its encoding.
- Each connection ID space counts its owed retirements. A bulk sender asked twice a packet, and each ask scanned 16
  entries a space to find none.
- Client samples in those symbols, 2 GiB at 1 MiB windows, one profile of about 5K samples each: from 6.1% to 2.6%,
  but `write_streams` rose from 3.2% to 4.2% as inlining moved, so about 2.5 points net (9.3% to 6.8%). The process
  read 1.41 against 1.42 s of user time, and the board's five interleaved rounds against HEAD's binary are flat:
  - 1 MiB windows: client 1,233 against 1,238 MiB per CPU-second, both ends 717 against 706.
  - Fixed 64 KiB: client 801 against 801, both ends 445 against 444.
- Proof: a seeded walk compares 3,863,478 bounds (64 seeds of writes, sends, losses, acknowledgements, wraps, FINs);
  the stream fuzzer checks the prefix at six bounds a send; the CID fuzzer's model checks `retirement_owed()` after
  every operation. Teeth: without `owe`'s increment the CID corpus replay fails (line 344); a cut chunk keeping its
  FIN differs on 3,385 bounds of the walk (the stream corpus does not reach it).
- Corpus replays (stream, CIDs, stream set, connection) pass; libFuzzer 180 s each: 752,424, 382,809 and 560,186 runs,
  clean. crd-net-tests debug: 1,281 of 1,289 cases pass, 8 skip; the 19 guards pass; LLVM 22 tidy clean on 5 files.

## Next

1. CI: read 47342913403 (including win-debug `diag10c`), then the first finished run holding 6706bc9c to this batch.
2. The slow-start window held to the flight a burst leaves, with this oracle: HyStart's round minimum at each round on
   both exact-1 ms rows (if it brings the jittered row's NewReno to no drop, keep the gate's bound and drop its
   `!= 0` check). Then the drain rule, then version 12 against the committed gate (its kept diff still lacks
   the line-635 exemption, the swap case and a fuzz assertion between 250 us and 1 ms).
3. The bulk gap: the slot facts (`path_open` 1.3%, `data_path` 13 calls a datagram), pacing 3.8%, the server's wakes;
   `QuicCidSpace::m_owed` to a `u8` beside its two bools; the stream fuzzer's MSVC build read in CI.
4. The bottleneck fixture's 1 ms rows (140 against 138 and 131): the phase at the first drop, to close the fixtures'
   disagreement.
