# 2026-12-15: COMPLY.1, the Sudan renewal read in the interim from SC/16536

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [COMPLY.1](../ROADMAP.md#slice-comply.1). Follows [interim readings](2026-12-15-comply-interim-readings.md).

- **CI.** Complete run 49555658650 (00f46470d, still running): every finished red, on 12 jobs, is the Sudan entry
  (`crd-repository-tools`, `crd-check-registers`, `crd-comply-sanctions-import`, both repository checks). Nothing
  else; nothing dispatched.
- **Digital Library, once more.** `191__a:"S/RES/2841 (2026)"` still returns an empty collection today.

<a id="reading"></a>
## Reading

The operator loaded https://press.un.org/en/2026/sc16536.doc.htm in an ordinary browser on 2026-12-15 and saved the
server's HTML byte for byte to `build/legal-reading/sc16536.doc.htm` (65,522 bytes, SHA-256
`f856542f385d905c4e033252ceaea68a0f79b871fdc537850c46dde928b74a4e`). `register-review.py interim` read it as press
release SC/16536 and recorded it on `un.res-2841-2026.sudan-renewal`, recheck 2027-01-15. The release reports that
on 11 December 2026 (10292nd meeting) the Council unanimously adopted resolution 2841 (2026), to be issued as
S/RES/2841 (2026), extending the 1591 Sudan sanctions regime (targeted sanctions and the arms embargo) until
12 February 2027, and the Panel of Experts' mandate until 11 March 2027.

## Landed

- `un.res-2841-2026.sudan-renewal`: effective 2026-12-11, sunset 2027-02-12, `interim` from SC/16536.
  `un.res-2830-2026.sudan-renewal` is deprecated on 2026-12-11. SD-DC/DE/DN/DS/DW and the 1591 note now name 2841.
- Calendar: the interim's recheck (2027-01-15, reads 2841) and the renewal's end (2027-02-12).
- `int.rules.toml` regenerated (INT generation reviewed 2026-12-15); the UN embargo generation is 20261215000000,
  its destinations' texts read up to 2026-12-15 (fresh to 2027-03-17).
- Tests: `test_the_un_embargo_is_written_from_the_resolutions` and `test_imported.cpp` follow the new generation;
  `screened()` now expects a gap per embargo by its own published and last fresh day, not one shared day.

## Evidence

- The `un-press` reader read the real saved page unchanged (SC/16536 of 2026-12-11) and printed the two operative
  sentences above; no reader fix was needed.
- win-debug: `crd-check-registers`, `crd-comply-rules-drift`, `crd-comply-sanctions-import`,
  `crd-comply-sanctions-imported` (1374 assertions in 8 cases; the UN reading is a gap on 2026-12-14 and 2027-03-18,
  fresh on 2027-03-17) and the whole `crd-comply-tests` (41 cases) pass. `test-repository-tools.py`: 379 tests OK.
- `check-registers`, `check-generated`, `check-master-plan`, `check-repository`, `check-allman-braces` pass.

## Next

Read S/RES/2841 (2026) itself once the Digital Library publishes it (`register-review.py read`, which drops the
interim), by 2027-01-15. Then NET-REACH's Remaining items in row order.
