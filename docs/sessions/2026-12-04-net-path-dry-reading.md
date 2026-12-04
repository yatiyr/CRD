# 2026-12-04: NET-PATH, the flight-burst bound's dry reading behind the polled host's fall, measured and not landed

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), Next 2 of [the two-train note](2026-12-04-net-path-two-trains.md). User
decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" Ran on this PC
(WSL2 linux-gcc-release, temporary switches in the polled-host case, all removed); no cloud machine.
**CI:** nothing to fix. 47228154795 has no failed test; its win-public-checks job was cancelled at 3 h 01 min (under
the 300-minute limit) while test 8,881 of 11,581 ran, no cause named in the log or annotations. Its win-asan shard 1
passed `crd-net-stream-poll-set` (14.8 s), which closes the fine-wait read. 47255677659 (d43bc8f8) is pending.

## Measured (rows: first write's MB/s, second write's after idle; 1 Gbit/s, 100 us round trip)

- HEAD, 500 us host over shallower queues (1 MiB windows): 120 MB/s down to 64 KiB with 10 reductions, so HEAD has no
  pin there. A 32 KiB queue gives 62.8 MB/s with no reduction (numbers only; no cause claimed).
- HEAD over stream windows (500 us host): 64 KiB 27.0/27.0, 128 KiB 48.3/28.6, 256 KiB 93.7/82.9; the 50 us host
  512.5/285.6 at 128 KiB. A second write after idle falls well under the first at 128 KiB.
- Cause shown by the A/B below: `QuicPathControl::on_app_limited` sets the dry flight on every reading, so a later
  flight that runs dry under the bound lowers it. A halving chain to the initial window is inferred, not traced (the
  64 KiB row is equal in both arms).
- Version 10 (two trains, engine hunks only): HEAD's reading 54.2 MB/s at 1 MiB (the 43%), the 50 us host's second
  write 285 MB/s. A reading that only rises while the bound holds (until idle): 120.2 and 1,194 MB/s, 128 KiB
  56.1/54.9, 256 KiB 120.1/118.1. Reading once a dry period (first reading after a send) leaves 54.2: not the cause.
  The drain is still needed: with the rising reading the 500 us host drops 341 with 5 reductions and the 50 us host
  402 with 4, against version 9's 32 with 2 and 30 with 2 (inside the test's 1,000 and 8, but ten times the drops).
- Not landed: on version 9 the rising reading costs the 50 us host's first write at 256 KiB 964 to 912 MB/s, and on
  both versions the 1 ms host whose window fits the path drops 60 datagrams with 1 reduction where HEAD drops none.
- A 2 MiB stream window override aborts on the fixture's 512-flight record (`m_count < kFlights`), an override
  artefact, not a finding.

Diffs kept outside the tree: `build/track-c-scratch/v10-full.diff` (version 10 with its temporary test lines),
`v10-engine.diff`, `dry-reading-modes.diff` (the three readings).

## Next

1. Build the loss-response comparison on a link that drops single datagrams (the 7.3 against 91 MiB/s at 0.1% was
   netem dropping whole segmented trains on the loopback, not an established gap).
2. The dry reading: rise-only kept off a 1 ms host whose window fits (why it drops 60), then version 10 on top of
   it and the drain.
3. The drain trace (one equal-drop 60 Hz row's cap against HEAD's). CI: the LEO learned-case times in the first
   finished run containing 1445af13; the first finished runs containing 550cdf96 and a431b572; win-public-checks'
   cancel cause.
