# 2026-12-14: NET-REACH, the path a client left answers the server's check, and the ChannelBind retry's mutants

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S83 decision 6](../design/network-foundation.md#ice-host),
[S89 decision 6](../design/network-foundation.md#ice-relay), the client's own moves (RFC 9000 sections 8.2.2, 9.3.3).

## CI

- 49181019986 (9a2b7e52f) is still queued; its finished reds are the register's Sudan entry only.
- 49192866498 (8d7380fc8) is pending.

## S83 decision 6's regression case

- **First attempt.** With the relay leg held past the direct validation and the generation retired at validation,
  there was no refusal in 20 of 20 runs. At both moves the client forgot the path it left as soon as the server
  followed (`leave_fallback`), so 6 to 7 of the server's section 9.3.3 check datagrams per move were dropped as
  `foreign_datagrams`, and the server's check timed out. One check datagram per move was read before that, with its
  PATH_RESPONSE owed (section 8.2.2), and that response never left.
- **macOS.** a97505578's cause for the macOS refusal is unproven. The answer it protected was never sent. Its log in
  49181019986 is the next read.
- **Fix.** The client keeps the path it left for one validation timeout after the follow (`Tuples::left_until_ns`,
  on the path timer), answers the check there, then forgets the path and retires its ID. A later move forgets it at
  once. A move that needs the kept path's peer ID gives the path up then; the server's next ID comes a round trip later.
- **S83 rule.** The rule now retires the generation once QUIC forgot the path left (`fallback()` empty).
  Retiring at validation refuses that answer and fails the server's check. HEAD's connection fails both arms.

## S89 decision 6: ChannelBind retry mutants

Four of five fail test_ice.cpp cases:
- `channel_wait` treating 403 and 420 as a minute.
- No epoch term in `selecting()`.
- No refused early-out.
- `bind()` not rearming.

The fifth, no joined term, was equivalent: `complete()` requires a joined user, and `leave()`, `join()` and `release()`
reset the user. That term is removed.

## Evidence (linux-gcc-debug; release for the board)

- Full `crd-net-tests`: 1,525 cases pass, 8 skipped (the netns cases need root). Move case: 25 of 25 on debug, 10 of
  10 on release. CTest guards pass, except `crd-check-registers` (the Sudan entry).
- Corpora replay clean: quic-connection, ice-host, ice-relay. libFuzzer `crd-fuzz-net-quic-connection`, 600 s, seed
  483: 25,803 inputs, nothing found.
- Loopback board: MiB per CPU-second, both ends, best of 5 interleaved rounds, guarded 64, relay attached; HEAD /
  8d7380fc8. 1 MiB: 880/867 and 877/875 plain, 863/853 and 873/864 guarded. Fixed 64 KiB: 526/526 and 525/523 plain,
  520/516 and 511/509 guarded. `deliver` stays inlined.
- Simulator case (two ID limits) holds the server's datagrams to the left socket until the client heard the follow.
  HEAD's connection fails it in 20 checks. Five mutants each fail a case: dropping at once, never dropping, no timer,
  a move keeping the earlier path, no give-up on demand.

## Next

Read the macOS log of 49181019986. Then the relayed rows on the loopback board (a TURN arm, a channel bound,
`rebind()` per relayed datagram). Then the TSan SEGV in `crd-hesap-tensor-permute-kernels-at-sse2` (job 151200083632),
on SIMD-PERF.
