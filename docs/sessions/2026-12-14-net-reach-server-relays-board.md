# 2026-12-14: NET-REACH, the board's server-relays arm and the relayed receiver's timers

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89](../design/network-foundation.md#ice-relay), [S92](../design/network-foundation.md#relayed-quic).

## CI

- **Reds:** every finished red of 49181019986 (16 jobs read) and of 49200743697 (android, ubuntu repository checks)
  fails only the register's Sudan entry: resolution 2830 ended on 2026-12-11, and S/RES/2841 is still HTML in ODS.
- **Dispatched:** complete run 49220329508 on 53fe90635, the first hosted run of 2eb2a1149's trains.

## What landed

- **Server-relays arm:** `crd-quic-board` takes `--turn` on a relay-only server. The server prints its relayed
  candidate as an SDP line and reads its client's host candidate from its input, because a TURN server relays
  nothing without a permission. `--peer-candidate` gives the client the server's candidate.
- **Driver:** `quic_board.py`'s `server relays` arm carries both lines, and `check_turn` proves both ends. The relaying
  end shows its path, wraps, unwraps, DF and probes, and the other end relays nothing.
- **Arm proof:** 25 mutated reports fail in `test_quic_board.py`. The arm passes 36 of 36 runs on linux-gcc-release
  (two loops at once) and the guarded board CTest passes 20 of 20 on linux-gcc-public-checks.
- **Cause found by the arm (perf):** the relaying server's end ran `IceRelay::timers` (6.25% of samples) and
  `TurnClient::settle` (4.28%) after every ChannelData. `on_datagram` ran flush and timers after every datagram.
- **Fix:** only a datagram that is not a peer's data runs them now. A peer's data reads only counters, `hears` and
  channel state, all read-only, and `poll` runs the timers at `due_ns`.
- **Fix proof:**
  - A new `[ice-relay]` case polls only at `deadline_ns()` while a peer sends every 20 ms for 25 minutes. Every
    datagram arrives, at least four refreshes go with no retransmission, and a held answer leaves the instant its
    grant arrives.
  - Skipping the timers after answers too fails that case. Reverting the fix is caught only by the board.
  - All relay, TURN, relayed-QUIC, ICE host and reach cases pass on win-debug (202) and linux-gcc-debug. The 20
    `[.netns]` cases pass under `unshare -Urn`; there the non-netns `[host-watch]` cases fail only because the fresh
    namespace's loopback is down.
  - libFuzzer ran 200 s each with no finding: ice-host 9,099 executions, ice-relay 296,244. The debug guards pass
    except the register's red.

## Evidence (linux-gcc-release, MiB per CPU-second at both ends, best of 5 interleaved rounds)

53fe90635's binary and this tree, run alternately in order and then in reverse.

| arm | 1 MiB, before | 1 MiB, after | 64 KiB, before | 64 KiB, after |
|---|---|---|---|---|
| crd-net | 862, 868 | 852, 863 | 520, 520 | 519, 513 |
| guarded | 854, 839 | 838, 854 | 519, 512 | 511, 509 |
| relayed (client relays) | 805, 806 | 795, 808 | 411, 410 | 415, 414 |
| allocated | 847, 844 | 848, 850 | 500, 509 | 511, 509 |
| server relays | 768, 770 | 792, 809 | 388, 398 | 405, 407 |
| server relays, server end | 1,659, 1,665 | 1,786, 1,814 | 825, 844 | 885, 883 |

- **Gain at the relaying server's end:** its gap to `relayed`'s direct server end (1,874 and 1,895) falls from 12% to
  4%.
- **No regression:** no other arm drops more than 2% in both runs. In `relayed` the client takes ACKs through the relay,
  only 8 per MiB, so that arm barely moves.
- **Receives:** the server end reads about 32 datagrams per receive whichever end relays, against 40 direct. The cut is
  in the relay's sends.

## Next

1. **CI:** read 49220329508, the push run of this batch's last commit, and the rest of 49181019986 and 49200743697.
   Check the TSan permute case and macOS's move case; a red prints its first refusal.
2. **Relay:** the relaying receiver's remaining 4% (`on_datagram` and the unwrap), then the relay's 32 datagrams per
   send.
