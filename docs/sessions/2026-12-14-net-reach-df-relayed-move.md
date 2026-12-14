# 2026-12-14: NET-REACH, a move onto a relayed path whose TURN server took DONT-FRAGMENT searches its path MTU

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic) decisions
2 and 4.

## CI

Read every failed job of 49200743697 (15 of 32 finished) and 49211649457 (3). They all fail on the register's Sudan
entry and nothing else (`crd-repository-tools`, `crd-check-registers`, `crd-comply-sanctions-import`), with no compile
or link error. The one exception is linux-gcc-public-checks, whose `apt-get update` failed three times, so that job
read no board.
- S/RES/2838 to 2840 are PDFs in ODS. 2841 to 2843 still return HTML.
- 49220329508 and 49234274807 (2703aba59) are still queued.

## What landed (tests only; no engine source changed, so no board run)

- **Real sockets** (`[client-migration]`, the ICE-restart move case): the client's Allocate asks S85's server for
  DONT-FRAGMENT, or does not.
  - Moved onto the relayed pair through a server that took it, the path searches. Each probe is a Send indication
    carrying DONT-FRAGMENT. On linux-gcc-debug the search ended at 1,460 bytes: an IPv4 peer's indication is then 1,500
    bytes, the server's slot. There were 15 probes, the IceHost's `relayed_probes` equalled the connection's new
    `path_probes`, and the server cut 9 indications.
  - Back on the direct pair, it has its ceiling and search again. The `at_validation` section runs only without
    DONT-FRAGMENT.
  - The search is expected only where the server took DONT-FRAGMENT and the client's sockets search (the platform
    gate of the relay-only case's mode 2).
- **Simulated** (`TurnStandIn`, probe bound 1,400): after the move the ceiling is the probe bound. Each probe leaves
  as the relay's own, and the stand-in loses every one, so the search completes at the floor. Data stays ChannelData,
  and the relay dropped nothing.
- **Unit** (`[path_control]`): a restart onto a relayed path searched from the floor up to its probe bound keeps
  nothing of the direct path's proven 1,472 bytes.

## Evidence

- `[relayed-quic],[client-migration],[path_control],[quic-pmtu],[ice-relay]` pass 109 of 109 cases in three runs
  (linux-gcc-debug, WSL).
- Two mutants, each killed:
  - relayed paths never search (`QuicHost::limit`): fails both arms;
  - the probe bound not applied to the most: fails the simulated arm. It is equivalent over real sockets, where the
    slot's 1,468 bytes is the lower bound.
- An ACK, a loss or a Packet Too Big of a packet sent before the move is not the new path's: `QuicRecovery::on_path`
  is false for it after `restart_path`'s floor. That was already so; no change.

## Next

1. CI: 49234274807, 49220329508 and the open jobs of 49200743697 (macOS's move case among them). Then dispatch one
   complete run on this batch's head.
2. NET-REACH in row order:
   - a relay-only server's stateless answers (Retry, Version Negotiation, a refusal) reaching its client through the
     relay over real sockets;
   - a relayed socket closing under a live connection.
