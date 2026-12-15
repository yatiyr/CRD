# 2026-12-15: NET-STD, the light review after IETF 127

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-STD](../ROADMAP.md#slice-net-std). Report: [the run's record](2026-12-15-standards-register-light-review.md).
Contract: [snapshot and review](../design/registers.md#snapshot-and-review).

- **Why now:** the register's light scan after IETF 127 fell due on 2026-12-15, with 18 entries' own reviews. From
  2026-12-16 `crd-check-registers` would fail on every lane (shown with `--today 2026-12-16`).
- **Reader defect fixed:** `read_iana` dropped every record keyed by a span, so RFC 10069's PATH_ACK (0x3e-0x3f)
  read as `path_ack` "assigned another value". A span record now confirms a value of its span named as the family,
  or the family and a qualifier, word by word (`path_ack_ecn`). Unassigned spans confirm nothing. Mutants (whole
  name only; first word only) fail the new test.
- **Pins move with code:** before, an applied run silently re-pinned an `implemented` draft to a new revision.
  Such a revision is now a proposal with the day the pinned one expires. Each entry the run read whose own review was
  due moves to the new `next`, and one added since the last snapshot joins it; an entry read by hand moves with
  its reading. Four mutants fail the new test.
- **Follow-up fixes:** only an RFC Editor or datatracker read counts as reading an entry; an IANA file naming a
  hand-read entry's codepoint does not. A family's first words never confirm a name IANA holds elsewhere
  (`ack_frequency` at 0x02 is a mismatch). Each case failed on the first push.

<a id="decision"></a>
## Decision: QUIC draft codepoints awaiting IANA

QMux (4 codepoints), address discovery (3) and receive timestamps (4) are `implemented` with draft values IANA does
not list, yet the register held them as verified. They now carry `verified: false` and `awaiting_iana`, the
mechanism of the user order of 2026-11-03, applied under the user's 2026-11-01 words that the network module use
"the latest algorithms and techniques" with each draft pinned in the register. Their constants moved to
`iana::unverified`, and every user in `crd-net` and its tests names them so.

<a id="read-by-hand"></a>
## Read by hand

- **draft-ietf-mls-pq-ciphersuites-08** (21152 bytes, SHA-256 `57db5481…156072`) against -07 (`d91e3145…846b08`):
  editorial only (wording; RFC 9846 replaces the rfc8446bis reference). Codepoints unchanged: the pin moves to -08.
- **draft-ietf-quic-receive-ts-04** (`a57d416c…6574a3`) against -03 (`03387cf5…4e8e75`) is a wire change:
  - new transport parameter codepoints 0x1fed5311 and 0x1fed5312;
  - Additional Timestamp Delta Count (count minus one);
  - new errors: frames outside 1-RTT, a negative packet number, an exponent above 20, a delta past 2^62-1;
  - plausibility checks (section 7.3).
  The pin stays at -03, which expires on 2027-01-21; the code and pin move to -04 next.
- **NIST IR 8547:** CSRC answered 503 (Cloudflare) and was not read. The DOI's PDF is a re-issue: ModDate
  2026-11-05, 739649 bytes, SHA-256 `3049cdfd…2dc280`, against the 742743 bytes read on 2026-11-01. Its schedule
  is unchanged: deprecated after 2030 and disallowed after 2035, and the federal dates 2030-12-31, 2031-12-31 and
  2030-01-02. Its review moves with this reading.

## Evidence

- `check-registers.py --today 2026-12-16`: only the Sudan entry. The register's own and every entry's review are
  due on 2027-04-06. `test-repository-tools.py`: the register classes pass; the full run fails only on Sudan (one
  CiEvidence case errored once and passed alone: this host's known misexecution).
- The constant renames change no generated code. linux-gcc-debug built `crd-net-tests` and the qmux and
  quic-codec fuzz targets, and passed `[qmux]`, `[qmux-early]`, `[quic-tp]`, `[quic-frame]`, `[websocket]` and
  `[ws-tunnel]` (142 cases), the fuzz corpora and `crd-check-generated`. win-clang-cl and win-debug built
  `crd-net-tests` and `crd-crypto-tests` with no warning, and win-clang-cl passed `[qmux]`, `[quic-tp]` and
  `[quic-frame]`.

## Next

Pinned drafts that fail before the next scan unless a person moves them:
- 2027-01-07: `quic.qmux` -02 and `crypto.hpke-pq` -05 expire (no newer revision on 2026-12-14);
- 2027-01-21: `quic.receive-timestamps` -03 expires (move the code to -04 first);
- 2027-02-10: the reviews of `cc.bbr`, `cc.prague`, `cc.scream` and `cc.gcc` fall due;
- 2027-02-16: `quic.address-discovery` -01 expires.
Then NET-REACH: TURN over TCP and TLS listeners.
