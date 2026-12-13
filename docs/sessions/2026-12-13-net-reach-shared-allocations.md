# 2026-12-13: NET-REACH, TURN allocations shared by a host's sessions

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S89 decision 3](../design/network-foundation.md#ice-relay).

CI: 49062956894 (4cc4b4a49) has 24 failed jobs and 5 still running. Every failure is the register's (Sudan: S/RES/2841
still returns HTML from ODS, 2840 a PDF), `crd-comply-sanctions-import` on the same entry, or the four standards
entries HEAD already marks implemented. The one exception is linux-gcc-arm64-debug's wait case, on a commit before
ac8a2a67d. 49073880985 is still queued. Nothing from this track.

## What landed

- RFC 8656 section 7.2 allows one allocation per 5-tuple, and a host's sessions share its sockets, so a second
  session's Allocate would meet 437. `IceRelay` is now one relay a host, each session a user (`join`, `leave`,
  `next`, `done`, `complete` take its number). A made allocation is a joiner's candidates at once (no Allocate, no Ta);
  a wanted one is made at a waiting user's Ta, its retries paid by that user while it stays, then by the relay's own
  Ta on the floor; an ended one is made again for a joiner once a delete on the wire is answered.
- Candidates are told level-triggered against each allocation's epoch; permissions are the union of the users' asks;
  a channel is unbound when no user selects its peer; section 8.3.1's release waits for every user to settle; `send()`
  refuses a peer no user asked for.

## Evidence

- `[ice-relay]` has 15 cases (2 new). They cover three sessions on one allocation through its whole life (one
  Allocate, a late joiner, the permission union and prune, a leaver's channel expiring while the other's lasts 11
  minutes, the delete and the remake, the late looker told Lost first). They also cover a restart keeping the shared
  channel, the orphaned retry, a lost base under an Allocate, and a 486 wait refusing a late joiner.
- Mutations: 11 of 11, one per rule, each fail a case. The first round left three rules untested (lost base, failed
  try, epoch Lost), each now with a case, plus one equivalent mutant (replaced). One redundant branch was removed.
- win-debug `[ice]`, `[ice-host]`, `[turn]`, `[turn-client]`, `[stun]`: 159 cases pass. linux-gcc-debug: 159 of 161
  (the two root-only namespace cases). LLVM 22 tidy is clean on the changed sources; the Allman check passes.
- `crd-fuzz-net-ice-relay` runs two users (join, leave, complete), each user's events checked, and every Allocate paid
  by a Ta claimed at that instant. libFuzzer (600 s, 2 jobs) found a send toward a peer the users had dropped; it is
  fixed and kept as a seed beside a unit check (both fail without the fix). The rerun: 667,560 executions, no
  finding. Three new seeds; the corpus replays clean. The restated Allocate oracle fails the corpus when the Due loop
  allocates unclaimed, as the floor oracle does when a retry is granted unclaimed. linux-gcc-release (LTO) builds
  `crd-net-tests` and the relay fuzz target with no warning.

## Next

TURN's client host on the I/O loop's sockets over this relay: TURN answers, Data indications and ChannelData from a
relaying source routed to it, the loop's ChannelData test gated per socket and measured on the loopback board,
relayed bases sending through it, QUIC on a selected relayed pair.
