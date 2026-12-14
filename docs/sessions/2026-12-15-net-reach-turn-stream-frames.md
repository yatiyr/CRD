# 2026-12-15: NET-REACH, TURN's messages on a stream

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S85 decision 10](../design/network-foundation.md#turn).
Follows [the scripted trains](2026-12-15-net-reach-scripted-trains.md).

- **CI:** nothing from this track. 49345283747's newly failed linux-arm64 lane (linux-clang-arm64-debug) fails only
  `crd-check-registers`, `crd-comply-sanctions-import` and `crd-repository-tools`: the register's Sudan entry. Every
  dispatched run (49399653981, 49397897788, 49383825860, 49370813573, 49356378314) still reads queued, the two the
  operator cancelled included; none was dispatched or cancelled.
- **Landed (the first slice of TURN over TCP and TLS):** `turn_frame` tells a stream's next message by its header
  (RFC 8489 6.2.2, RFC 8656 12.5): ChannelData (first byte 64 to 79) as 4 + Length padded to four, STUN (0 to 63)
  as 20 + Length with the length a whole of fours and the cookie in place. Any other first byte, an odd length or
  another cookie is Invalid at the first byte that shows it, and the connection closes: a stream cannot be read past
  a message of unknown length. A Partial frame names the whole message's bytes once its length is read.
  `turn_stream_bytes` pads what a server writes. `TurnServer::on_closed` ends a closed connection's allocation
  (counted in `closed`), since nothing can refresh or use it after the close; one already past its lifetime ends as
  expired. A TLS or DTLS record (first byte 20 to 63) fails the STUN branch's length or cookie.
- `crd-fuzz-net-turn`: op 0 with bit 7 feeds bytes as a client's stream. Each framed message goes to the server, with
  oracles on its length, every prefix Partial and ChannelData padded. Op 7 with bit 7 closes a client's connection;
  the close may end that 5-tuple's allocation alone, its relays closed. New seeds: `stream-close` (seed-0a337545...),
  `stream-frames` (seed-8e4c2570...) and `stream-refused` (seed-2944e8ac...).

## Evidence

- New `[turn]` cases: the framing of a three-message stream at every prefix, the longest of each kind, and each
  Invalid form; a close that ends the allocation (relay closed, use reported, nothing relayed after), other 5-tuples'
  closes ending nothing, and the 5-tuple allocating afresh.
- Mutants, each failing the committed corpus: `on_closed` ending nothing (the relay oracle), ending nothing but
  counting (the counter oracle), and four in `turn_frame`: no padding, no whole-of-fours length, no cookie check, no
  first-byte check. Two seeds were fixed before adoption. A first `stream-close` named client 1 and missed the first
  mutant. `stream-frames` ended on a lone reserved byte and missed the last.
- `[turn]` (39 cases) and the corpus pass on linux-gcc-debug, win-debug (MSVC), win-clang-cl and
  linux-gcc-release (LTO). LLVM 22.1.8 tidy is clean on turn.cpp, fuzz_turn.cpp and test_turn.cpp.
- linux-gcc-debug: all of `crd-net-tests` (1,564 of 1,572 cases pass, 8 skipped), the lane's `crd-no-*` and
  `crd-check-*` CTests (but `crd-check-registers`, the Sudan entry) and the corpora of every fuzz target that
  includes turn.hpp (turn, turn-client, turn-host, ice-host, ice-relay).
- `fuzz.py run` on linux-clang-fuzz-search, 600 s: 1,039,659 executions (1,729 a second), corpus 10 to 1,509, no
  artifact.
- The first DTLS vector was wrong (its length bytes `FD 00` are a whole of fours); win-debug's run caught it, and
  the case now checks a DTLS 1.2 header Partial at 7 bytes and Invalid at its cookie.
- No hot path changed: the UDP host, its `serve`/`stage` and the QUIC paths are untouched, so no board ran.

## Next

The server host's stream listeners. They need one wait over a `DatagramPoller` and a `StreamPoller` (how `ReadySet`
nests), and per-connection bounds: send buffer, partial frame, idle, no allocation. Then the client over a stream,
then TLS and DTLS. Carried, and first next batch: the `settle` ring-error seam (a test hook, as `TickClock`'s
`test_force_map` is) and the loop's watch handle on the board.
