# 2026-12-01: CI red on every lane fixed by the legal register's full review, and two CI defects behind other reds

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path) (track C's CI-first duty). Ran on this PC; no build tree, no cloud machine.

## The red

Scheduled CI 45993230695, 46139613402, 46257677250 and 46423616311 (all at 75f15d9a) failed every lane on one test,
`crd-check-registers`: the legal register's full review fell due on 2026-11-26 while the track was stopped, and
`tr.5651.game-platforms`, `-game-platform-ratings`, `-icta-rules` and `-under-15` passed their review day. Read in
46423616311: 23 CTest lanes had that one failure (linux-gcc-asan also TP-5's registered mikktspace case) and both
Repository checks carried the same FAIL lines. 45814822402 (2026-11-26, same commit) was green on every job.

## The review

`register-review.py` plan (full), fetch (359 records), compare --apply and read, then by hand: the
[re-research](../research/2026-12-01-law-5651-game-platforms-re-research.md) and the scan's
[report](2026-12-01-legal-register-full-review.md). Law No. 5651 Additional Articles 4 and 5 were read from the
consolidated text (version 2026-07-24 (7590)); three entries are recorded read and next reviewed on 2027-03-01;
`tr.5651.under-15`'s obligation gains paragraphs (22)-(23). The ICTA game-platform regulation is still unpublished
(31 gazette issues read), so `tr.5651.icta-rules` stays `watch` until the 2026-12-31 quarterly review. The 2026-12-02
AI Act and 2026-12-09 PLD days are confirmed from EUR-Lex. `us.dmca`'s dead uscode.house.gov link moves to GPO's
govinfo.gov. The eleven rule generations were reviewed (the register snapshot day is in each file). The next review
is a light scan on 2026-12-27. `check-registers`, `check-generated` and `gen-comply-rules --check` pass.

## Two other reds, fixed at their cause

- linux-gcc-public-checks (46423616311): Launchpad answered SoftHSM2's pinned .deb with 503 four times, then a
  redirect loop, which `pins.transient` did not retry, so the fifth wait never came. A 3xx reaching urllib's error
  path (a loop or the redirect limit) is now transient like a 5xx; test in `test-repository-tools.py` (teeth: fails
  without the change).
- win-asan shard 2 (45670142422): `crd-ci-orchestrator`'s 403 to a POST with a body died with WSAECONNABORTED. The
  coordinator refused a call without reading its body on a kept-alive HTTP/1.1 connection, so the body parsed as the
  next request (501) and the close reset the client before it read the answer. A refused call now drains its body
  within the JSON limit (a body over it ends the connection). New test sends a refused POST, Content-Length and
  chunked, then a GET on the same socket: 403 then 200 (teeth: 403 then 501 without the drain).
- 45648028909's win-tidy `kTrain`/`kPackets` findings were already fixed (e1b3c61a, 75f15d9a).

## Next

NET-PATH's regression items from [2026-11-25](2026-11-25-net-path-turn-regressions.md): slow start's window held to
the flight a turn's burst leaves, the probe step rule on the queue sweep, then BBR's loss-taught burst bound.
