# 2026-12-02: NET-PATH, a coarse host's drain read from its probe's acknowledgements, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 1 of [2026-12-01](2026-12-01-net-path-window-held-to-flight.md).
User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on
this PC (WSL2 linux-gcc-release, the scratch grid and two-flow case, both removed); no cloud machine. **CI first:**
nothing new to fix; 46737169363's one failure is the cut Vulkan SDK download that e58dbfbd retries.

## Tried (engine unchanged at the end)

A `TurnDrain` beside `HostTurn`: once a probe's depth is proven past one train on a host whose turn is 1 ms or more,
its next 2 to 8 turns (as many as keep the queue they would fill within the probe's length) send the new length, the
turns after them keep to the old one, and the acknowledgement instants between the first and the last read the bytes
the path drained a turn. A reading half a datagram short teaches the cap that drain (no congestion event, hold
doubled); a pass ends the drain rounds; a loss in those turns teaches the bytes before it, at least the old length.

| Grid (600 rows, seed 7; link % / drops / reductions) | HEAD | variant 8 |
|---|---|---|
| 1 Gbit/s, 1 ms turn, 20 ms, 256 and 512 KiB (NewReno, CUBIC) | 87.9-92.0 / 164-291 / 3-7 | 96.17 / 0 / 0 |
| 100 Mbit/s, 60 Hz, 256 KiB, 0.1-20 ms | 71.7-95.8 / 125-326 | 83.7-96.4 / 59-93 |
| 100 Mbit/s, 60 Hz, 512 KiB (8 rows) | 93.99-96.49 / 777-919 | 93.90-96.42 / 0-2 |
| 1 Gbit/s, 1 ms turn, 0.1-2 ms (9 rows) | 99.52-99.89 / 484-803 | 99.42-99.74 / 0 |
| 1 Gbit/s, 60 Hz (16 rows) | 11.75-23.99 | 0.01-0.05 lower |

15 rows better, 552 unchanged (BBR, every finer host), 33 below HEAD by 0.01 to 0.17 points. The two-flow share (a
1 ms host beside an exact-timer one at 1 Gbit/s) is identical: 17.5% to 23.9%. The net tests pass except the storage
case: CUBIC grows from 664 to 792 bytes, past a third of GCC's 2,240-byte slot. Variants 1 to 7 showed that a reading
at the probe's own turns multiplies a shallow queue's probe drops (64 KiB: 63 to 144), that the drain rounds' loss
rule sends a probe cut by its second turn's loss back to the old length (60 Hz 256 KiB: 74.5%), and that a pass within
a whole datagram lets 126,000 bytes a turn into a 125,000-byte path (20 ms 512 KiB: 73.4%). Kept outside the tree.

## Next

1. The 1 Gbit/s short rows: a whole-datagram cap sends 124,800 bytes a turn where 125,000 drain, and the pacer's
   credit refills to its burst each turn, so a burst that carries the reading's remainder from turn to turn.
2. The 60 Hz rows: a passing reading completes after its round's end in the same instant, one turn late; grow there.
3. A pass with no instant between the first and the last only when the counted instants are a turn apart (a receiver
   acknowledging once a round shows two whatever the path drains), proven by a `QuicConnection` case and the fuzzer.
4. The reader within 80 bytes; then the full grid, GRID_DEEP, 8 seeds and the board against HEAD before it lands.
