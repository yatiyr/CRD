# 2026-12-01: a pinned download cut short is retried, not refused by its checksum

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path) (track C's CI-first duty). Ran on this PC; no build tree, no cloud machine.

## The red

Push run 46737169363 (c13b324b): linux-gcc-public-checks failed in `install-vulkan-validation.py` with
`SDK checksum mismatch: expected 3bf0f762..., got 2dd77025...`. LunarG's `files.json` still lists the pinned SHA-256 and
size (288,040,252 bytes) for 1.4.341.1, a HEAD answers that Content-Length, and linux-gcc-debug, -release and
-relwithdebinfo passed the same step in 48-57 s: the archive did not change. The failed step ended 1.4 s after it began,
so its body was far short of 288 MB: most likely a cut transfer, possibly a complete short error body. The log cannot
tell them apart; the mismatch message now names the bytes read, which settles it on the next occurrence.

## Cause

`http.client.HTTPResponse.read(amt)` ends a sized body that the peer closed early as a short read (its source says it
"ideally" would raise `IncompleteRead`), so `shutil.copyfileobj` wrote a short `.partial` and `pins.download` handed it
to the checksum, which is never retried. A complete short body whose own Content-Length matches is still not retried: a changed
file looks the same, and the pinned checksum stays the judge. The retry list already meant to cover "a truncated body".

## Fix

- `scripts/pins.py`: after the copy, a body shorter than its announced Content-Length raises
  `http.client.IncompleteRead`, which the existing transient rule retries after the pinned waits. A checksum mismatch
  now also names the byte count it read. A refused HTTP error is closed when caught (Python 3.14 warned on each one at
  collection, and the warning landed in a later test's captured stderr: `-k download -k fetch` failed
  `test_fetch_fails_cleanly_on_a_file_cut_short` on HEAD).
- `.github/workflows/ci.yml`: the six "Compiler cache statistics" steps run only when "Install pinned sccache"
  (`id: sccache`) succeeded, so a job that failed earlier no longer adds an exit 127 for a missing binary.
- Test: a 5-byte body announced as 12 is retried once and the full body kept (teeth: fails with HEAD's `pins.py`).
  `test-repository-tools.py` 371 tests pass; check-ci-tiers, check-repository, check-master-plan, check-generated pass.

## Next

Register days ahead (`check-registers.py --today` swept to 2027-01-26): 2026-12-11 UN resolution 2830 (Sudan) ends
and needs the renewing resolution read; 2026-12-15 the standards register's light review; 2026-12-27 the legal
register's light scan; 2027-01-07 three pinned drafts expire. Then NET-PATH's regression items from
[2026-11-25](2026-11-25-net-path-turn-regressions.md).
