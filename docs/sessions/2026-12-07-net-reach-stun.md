# 2026-12-07: NET-REACH, STUN

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), first slice. Contract: [S80](../design/network-foundation.md#stun).
CI first: complete-tier runs 47705588896 (2bec877f8) and 47696320507 (c19cd7538) were both still queued in preflight;
nothing to fix.

## What landed

- `crd/net/stun.hpp`: the RFC 8489 reader (whole-message checks, section 9's counted attributes, FINGERPRINT),
  writer, MESSAGE-INTEGRITY and MESSAGE-INTEGRITY-SHA256, typed values, short- and long-term keys, USERHASH, the nonce
  cookie, `StunTransaction` (section 6.2.1's schedule, Ti, Karn, IntegrityViolated), `StunRto` and the stateless
  Binding server with short-term credentials.
- crd-crypto: `legacy_hmac_sha1` and `legacy_md5` (wire-dictated, decision S80.2), and gathered-part forms of the
  HMACs so a received message's integrity is checked under its rewritten length without a copy.
- crd-core: `base64.hpp` (the one owner of the alphabet; WebSocket's private copy removed) and `utf8_valid`
  (WebTransport's private copy removed). Capabilities `text.base64` and `network.reachability` registered.
- Register: 25 STUN codepoints (methods, attributes, error codes, password algorithms) generated into
  `register_ids.hpp`, each checked against IANA's stun-parameters.xml (SHA-256 8f64831a...) with the review's reader.
- Fixed on the way: `register-review.py plan` refused the whole register (quic.qmux's "QUIC Frame Types" had no
  source); QUIC Frame Types and Transport Error Codes now read from IANA's quic.xml, and a test holds every typed
  registry to a source. The next light review is due 2026-12-15. And four standards entries NET-PATH's close left
  planned (quic.recovery, quic.multipath, path.dplpmtud, path.l4s-architecture), which check-registers failed, are
  implemented with their evidence and stale notes corrected.

Sources read: RFC 8489 (SHA-256 3a1c97ec...), RFC 5769 (d1c05315...), RFC 9443 (fa426484...) and RFC 9287
(7555af12...), fetched from rfc-editor.org on 2026-12-07.

## Evidence (win-debug, this PC)

- `crd-net-tests "[stun]"`: 11 cases, 50,362 assertions, all passed; `[websocket],[webtransport]` with them: 101
  cases passed after the base64 and UTF-8 moves.
- `crd-crypto-tests "[net-reach]"` with the MAC and HKDF Wycheproof cases: 3 cases passed (HMAC-SHA-1 170 vectors).
- `crd-core-tests "[base64],[utf8]"`: passed. `crd-fuzz-net-stun` replays its 6 seeds clean.
- LLVM 22 tidy: every changed file parsed and clean.
- RFC 8489 B.1's printed MESSAGE-INTEGRITY-SHA256 reproduces only over a header stating 156 bytes while its
  attributes total 136 (decision S80.7); its USERHASH matches.

## Next

ICE with trickle and consent on the shared socket (demultiplexing, no grease bit), then TURN client and server with
long-term credentials, interop with coturn and libjuice, and a libFuzzer campaign of `crd-fuzz-net-stun`.
