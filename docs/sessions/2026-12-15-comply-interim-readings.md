# 2026-12-15: COMPLY.1, interim readings of an instrument not yet published

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [COMPLY.1](../ROADMAP.md#slice-comply.1). Contract: [registers, `interim`](../design/registers.md).
Follows [the relay over stream servers](2026-12-15-net-reach-ice-relay-streams.md).

- **CI.** Complete run 49555658650 (00f46470d, still running): every finished red is the Sudan entry
  (`crd-check-registers`, `crd-comply-sanctions-import`, `crd-repository-tools`' UN embargo case) on win-vs,
  android, linux-gcc-release, linux-gcc-arm64-debug and both repository checks. Nothing else; nothing dispatched.
- **Sudan.** Resolution 2830 (2026) ended on 2026-12-11. S/RES/2841 (2026) is still unpublished: the Digital
  Library has no record (`191__a:"S/RES/2841 (2026)"`, empty), and ODS redirects to its error page. The UN press
  release SC/16536 cannot be read by a script either: press.un.org answers with a 3,038-byte JavaScript challenge
  page (main.un.org with an empty 202). The challenge is bot detection, so it is not worked around, and the
  challenge bytes are not pinned. The entry stays red until a person saves the page (next).
- **Landed: an honest interim reading.** A legal entry may carry `interim` (`source`, `document`, `read`, `sha256`,
  `recheck`): an official page of the instrument's jurisdiction reporting the text of an instrument adopted but not
  yet published, held for at most 31 days and never written as the instrument's `consolidated` reading.
  `check-registers.py` fails it from the day after `recheck`, when it is kept after the instrument was read, and when
  it is off the jurisdiction's official hosts. An embargo destination may rest on it, labelled `interim reading:
  <document>` in the generation's texts, until `recheck`; the importer refuses it after that.
  `register-review.py interim --file PAGE --url URL --entry ID --recheck DAY --ref DOC` reads a saved page through the
  new press.un.org reader (`un-press`: the release's symbol and its first day, in the year its address files it
  under) and records the bytes' SHA-256. It refuses a page that never names the entry's resolution, and it prints
  the sentences that name the resolution or a day its measures run until. `read` drops the interim once the
  instrument's own text is recorded. The rule generation keeps rendering such an entry `read = false`.

## Evidence

- `test-repository-tools.py`: `InterimReadings` (holds through the recheck day, fails the day after; the 31-day
  bound, an unofficial or http source, a read day after today, a bad digest, missing keys, kept after the
  instrument's own reading); `RegisterReview.test_interim_records_a_saved_press_release_and_refuses_anything_else`
  (the challenge page, a wrong year, another resolution, an address with no interim reader, the recheck bounds,
  an instrument already read, an unknown entry, each leaving the register unchanged; then the recording, the
  operative sentences, and the guard's pass and lapse on the written tree);
  `SanctionsLists.test_a_destination_rests_on_an_interim_reading_until_its_recheck_day` (generation texts, lapse
  in guard and importer, an unverified source, a new generation once the instrument itself is read).
- Teeth: removing the interim check fails 10 cases, the lapse clause alone fails 1, and the importer's lapse fails 1.
  `read` keeping the interim fails `test_read_records_what_a_person_read_and_refuses_anything_it_cannot_prove`.
- The `un-press` reader has met only fixture pages. If it refuses the real saved page (for example, if the first
  day on it is not the issue day), the reader is fixed against that file; the person saving it is not at fault.
- The four register classes (90 cases) pass except the known Sudan case; `check-repository` and `check-master-plan`
  pass.

## Next

First re-query the Digital Library for S/RES/2841 (2026): if its record exists, read the resolution itself
(fetch and `read`), with no interim. Otherwise the user opens https://press.un.org/en/2026/sc16536.doc.htm in a
browser and saves it with "Save page as, Webpage, HTML only" to `D:\Dev\cerid\build\legal-reading\sc16536.doc.htm`.
Then add the entry's skeleton and run `python scripts/register-review.py --register cmake/legal-register.json interim
--file build/legal-reading/sc16536.doc.htm --url https://press.un.org/en/2026/sc16536.doc.htm --entry
un.res-2841-2026.sudan-renewal --recheck 2027-01-15 --ref <that batch's note>#reading`. Then finish the entry
from the printed text, with `effective` 2026-12-11 and the release's own end day. Then deprecate
2830, repoint SD-DC/DE/DN/DS/DW and their bases (and the 1591 note), regenerate `int.rules.toml` and the UN
embargo generation, update `test_imported` and `test_the_un_embargo_is_written_from_the_resolutions`, and run
`crd-comply-sanctions-imported`.
