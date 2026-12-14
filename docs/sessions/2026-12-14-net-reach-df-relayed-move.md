# 2026-12-14: NET-REACH, a move onto a DONT-FRAGMENT relay searches, and a relaying server's refusals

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

## A relay-only server's answers to Initials (second commit)

- `RealHosts` and `RelayedWorld` take the QUIC server's terms (`ServerTerms`: its handshake rules and connection limit).
- New real-socket case: a relay-only server proves every address by a Retry and serves one connection at most.
  - The first client follows the Retry, and its token proves the address the relay gave the server.
  - The second client's Initial is refused, and the CONNECTION_REFUSED close comes back through the relay and ends
    it. The error is the transport's (not the application's) and came from the peer.
  - Nothing left from the socket under the relayed one, nothing was dropped and no consent was refused.
- The counts per client are the datagrams of its first flight. Its ClientHello with a hybrid key share fills two, and
  each tokenless Initial gets a Retry. The first build expected one; the case now reads the first client's count and
  checks that the second matches it.
- 10 of 10 runs pass. Two mutants are killed:
  - `QuicHost::push` drops a relayed answer: the refusal never arrives;
  - `IoLoop::queue_answer` drops a relayed answer: the Retry never arrives.
- `[quic-client],[ice-host]` pass 76 of 78. The other two are `[.netns]` fixtures that need `unshare`, as before.

## Next

1. CI: 49234274807, 49220329508 and the open jobs of 49200743697 (macOS's move case among them). Then dispatch one
   complete run on this batch's head.
2. NET-REACH in row order: a relayed socket closing under a live connection (its allocation lost: a Refresh refused,
   the TURN server gone). Then restoring a base by Refresh, and the rest of the Remaining items.
