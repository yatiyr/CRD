# 2026-12-03: NET-PATH, a coarse host's drain reading with its remainder carried, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [2026-12-02](2026-12-02-net-path-turn-drain-read.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (WSL2 linux-gcc-release; win-clang-cl and win-asan objects); no cloud machine.
**CI first:** nothing to fix: 46929886502 (d9860bd1) has no failed job (win-debug still running), 46966148616
(b7d441a2) pending. clang-cl and win-asan compile `stream_poller.cpp`, `stream_socket.cpp` and
`test_stream_poller.cpp` (the `WSAEventSelect` path); ARM64 is CI's.

## Landed

- The window controllers' grid as a hidden test, `crd-net-tests "[.grid]"`: NewReno and CUBIC at 100 Mbit/s and
  1 Gbit/s, 0.1 to 20 ms one way, exact, 50 us, 250 us, 1 ms and 60 Hz turns, 64 to 512 KiB queues; one line a row
  (link share in hundredths of a percent, drops, reductions), so two builds diff. It runs in about 30 s (release).

## Tried (engine unchanged at the end; diff kept as build/track-c-scratch/drain-carry-c2.diff)

The 2026-12-02 `TurnDrain` ported to HEAD, then three variants; rows are link % / drops / reductions.

| Row (NewReno unless named) | HEAD | port | + carry | + carry, queue guard |
|---|---|---|---|---|
| 1 Gbit/s, 1 ms turn, 0.1 ms, 512 KiB | 99.88/516/16 | 99.73/0/0 | 99.86/0/0 | 99.86/0/0 |
| 1 Gbit/s, 1 ms turn, 1 ms, 256 KiB | 92.71/613/17 | 99.42/0/0 | 99.56/746/0 | 99.56/0/0 |
| 1 Gbit/s, 1 ms turn, 20 ms, 512 KiB | 92.59/978/3 | 92.26/0/0 | 92.37/0/0 | 92.37/0/0 |
| 1 Gbit/s, 60 Hz, 0.1 ms, 512 KiB | 23.99/434/0 | 23.93/434/0 | same | same |
| CUBIC 100 Mbit/s, 60 Hz, 20 ms, 512 KiB | 90.38/489/6 | 90.10/0/0 | same | same |
| Grid: better / equal / below HEAD | | 33/324/43 | 33/324/43 | 35/324/41 |

- Carry: a turn sends the reading's bytes past whole datagrams as one more datagram once they fill one, where the cap
  in whole datagrams sent 124,800 bytes a 1 ms turn into a 125,000-byte drain. Alone it over-reads: the reading
  124,971 then 125,142 (a mean of whole datagrams over a few instants) fills a 256 KiB queue (746 probe drops).
- Queue guard: the extra datagram only while the latest RTT sample is under one host turn past the minimum. Every
  1 ms row at 256 and 512 KiB then drops nothing and sits within 0.02 to 0.04 points of HEAD, which drops 493 to 1,073 there; the
  20 ms 512 KiB NewReno row stays 0.22 under (0 drops against 978).
- Still below HEAD: every 60 Hz row the port changed, by 0.01 to 0.28 points: the 1 Gbit/s and 128 KiB ones with
  equal drops, the 100 Mbit/s 512 KiB ones with 0 to 8 drops against 472 to 917. Two drain turns in place of eight
  move none of them, so the drain turns' length is not the cause.
- Not landed: 41 rows below HEAD on link share breaks the never-regress rule, however many drops they save.

## Next

1. The 60 Hz rows' loss: trace one equal-drop row's cap against HEAD's (growth held while a reading is busy, or
   the drain turns' loss floor in `teach_train`), then the 20 ms 512 KiB row; land when no grid row is below HEAD.
