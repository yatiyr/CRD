# Law No. 5651's 2026 game-platform and under-15 duties: the legal register's full re-research

<!-- doc-role: reference -->
> Technical reference and proposals; verify dated claims against current contracts/source. Live slice state exists
> only in [ROADMAP](../ROADMAP.md). Rules: [AGENTS](../../AGENTS.md). Agent entry: [START_HERE](../../START_HERE.md).

**Date:** 2026-12-01. **Status:** Recorded research; the full run of the legal register's
[review](../design/registers.md#snapshot-and-review), owed since 2026-11-26 by the status changes the 2026-11-01 scan
found (`tr.5651.game-platforms`, `tr.5651.under-15`). Nothing in [ROADMAP](../ROADMAP.md) was edited by it.

## Method

`scripts/register-review.py plan --scan full` planned 293 sources; with the 80 documents their indexes name, 359 were
fetched over HTTPS on 2026-12-01 and pinned by URL, size and SHA-256 in the scan's report,
[2026-12-01-legal-register-full-review.md](../sessions/2026-12-01-legal-register-full-review.md) (14 hosts refused or
were unreachable; listed there). The downloads fall under the user's approval of 2026-11-01. By the user's order of
2026-11-01 (COMPLY at engineering depth) only the four overdue entries were read by hand; the other instruments not
yet read stay with the quarterly review of 2026-12-31.

<a id="reading"></a>

## Reading

- Law No. 5651, consolidated text at version 2026-07-24 (7590),
  <https://www.mevzuat.gov.tr/anasayfa/MevzuatFihristDetayIframe?MevzuatTur=1&MevzuatNo=5651&MevzuatTertip=5>,
  333645 bytes, SHA-256 `c478a1b048282c367496ce289e6913b0575dddc19962e13153fa84554747ff1e`. Read: Additional
  Article 4(7) and (20)-(25) and Additional Article 5(1)-(7), both as Law No. 7578 (22/4/2026) Articles 22-23 made them.
- Additional Article 5 holds every duty `tr.5651.game-platforms` and `tr.5651.game-platform-ratings` record: no unrated
  game (unrated only at the highest age criterion), unrated content removed, parental tools over account settings
  and paid transactions, the Authority's requests answered at once and within at most 15 days, a representative for a
  foreign platform above 100,000 daily accesses from Turkey. Paragraph (5) leaves the procedure and the age-rating
  criteria to a regulation of the Authority; paragraphs (6)-(7) set the fines (1-10 and 10-30 million lira) and the
  bandwidth throttling (30%, then up to 50%).
- Additional Article 4(7) and (20)-(21) match `tr.5651.under-15`. Paragraphs (22)-(23), which the entry's article
  cites, bind a social network provider above ten million daily accesses from Turkey to apply Article 8/A emergency
  orders within one hour and to keep content removed or blocked under the law off its own site; the entry's
  obligation now says so. Paragraph (24) (footnote 64) extends its fine of up to 3% of global turnover, then an
  advertising ban, to paragraphs (20), (21) and (23).
- No later amendment: the consolidated version is unchanged since 2026-07-24.

<a id="delta"></a>

## Delta

- `tr.5651.icta-rules` stays `watch`: the Authority's regulation under Additional Article 5(5) is not published. The
  Official Gazette's 31 issues of 2026-11-01 to 2026-12-01 (<https://www.resmigazete.gov.tr/eskiler/2026/11/>, the
  indexes concatenated: SHA-256 `7353b23582cf92e03535e33b859a36e59cc3c902fc4d49004c3b57e106a8e585`) list no regulation
  of the Authority and no law amending a registered Turkish instrument; BTK's home page (SHA-256
  `84080023fe72502905648f64c4a602ab3032b2228f1891ea9fa5507eeae98834`) names none. The 27 Constitutional Court norm
  decisions those issues carry are image scans; their effect on registered laws is read through the consolidated
  versions this scan fetched, none changed. Presidential Decision 11959 (2026-11-11) amends the UN 1267 asset-freeze
  list: data for COMPLY.1's importer, no change to `tr.asset-freeze`'s instrument.
- Calendar, confirmed from the primary texts: AI Act Article 111(4) (as Regulation (EU) 2026/1744 amends it, consolidated
  02024R1689-20260727) gives systems placed on the market before 2 August 2026 until 2 December 2026 for Article
  50(2); Product Liability Directive Articles 21-22 repeal Directive 85/374/EEC and require transposition on
  9 December 2026.
- `us.dmca`'s primary source (uscode.house.gov, 404 on 2026-11-01 and 2026-12-01) moves to GPO's govinfo.gov link to
  17 U.S.C. 512, added to the United States' official hosts.

## Proposed ROADMAP amendments

None.
