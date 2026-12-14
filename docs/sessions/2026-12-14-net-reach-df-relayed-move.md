# 2026-12-14: NET-REACH, a move onto a DONT-FRAGMENT relay searches, and a relaying server's refusals

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S92](../design/network-foundation.md#relayed-quic) decisions
2 and 4. Tests only; no engine source changed, so no board run.

## CI

- Every failed job of 49200743697 (15 so far) and 49211649457 (3) fails only on the register's Sudan entry.
- linux-gcc-public-checks died in `apt-get update`, so it gave no board reading.
- S/RES/2841 is still HTML in ODS; 2838 to 2840 are PDFs.

## What landed

- **Move onto a DONT-FRAGMENT relay.** The ICE-restart move case over real sockets runs with and without
  DONT-FRAGMENT. The direct search settles before the move.
  - Through S85's server that took it, the relayed path searched by Send indications carrying it: 1,460 bytes by 15
    probes, each counted as a `relayed_probes`.
  - Back on the direct pair, the path has its ceiling again.
- **Simulated move**, probe bound 1,400: every probe is the relay's own within the bound, and the search ends at the
  floor because the stand-in loses all of them.
- **Unit twin** (`[path_control]`): the restart keeps nothing of the direct path's 1,472 bytes.
- **Relay-only server's answers.** It proves every address by Retry and serves one connection (`ServerTerms` on
  `RealHosts` and `RelayedWorld`).
  - The first client follows its Retry and is served.
  - The next is refused, and the CONNECTION_REFUSED close crosses the relay and ends it.
  - The counts per client equal the datagrams of its first flight (two here). The hybrid key share is the likely
    reason; this was not measured.
  - The relayed answers number at least twice that flight.

## Evidence

- linux-gcc-debug (WSL): `[relayed-quic],[client-migration],[path_control],[quic-pmtu],[ice-relay]` passed 110 of 110,
  three runs. `[quic-client],[ice-host]` passed 76 of 78 (the two others are `[.netns]` fixtures that need
  `unshare`), and those 21 `[.netns]` cases pass under `unshare -Urn`. Both new real-socket cases passed 15 of 15.
  On linux-gcc-release the three changed move and answer cases passed 30 of 30. The `crd-check-*` and `crd-no-*`
  guards pass except the register, and clang-format leaves the added lines as they are.
- Four mutants were killed:
  - relayed paths never search;
  - no probe bound on the most;
  - `QuicHost::push` drops a relayed answer;
  - `IoLoop::queue_answer` drops one.
- One mutant survived: a probe's ACK from the path a move left still reaches the new path's search
  (`Events::on_acked`, the `on_path` return skipped for probes). No case holds a probe in flight across a move. This is
  a dated Remaining item.

## Next

CI: 49237617295 (8e535485f, complete), 49220329508, and the open jobs of 49200743697 and 49211649457. Then NET-REACH:
the surviving mutant's case, a relayed socket's close, and the rest in row order.
