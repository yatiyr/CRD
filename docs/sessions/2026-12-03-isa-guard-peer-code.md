# 2026-12-03: the ISA isolation guard leaves each image's peer code out of that image alone

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the last batch's first follow-up (`crd-check-isa-isolation` failing on
`crd-crypto-board`). User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY
DEFERS!" Ran on this PC (WSL2 linux-gcc-release and -public-checks, win-debug's configure); no cloud machine.
**CI first:** nothing to fix: 47145919752 (f46a0566) has no failed job (win-asan and win-debug still running);
47176114382 (96cd2090) is pending.

## Cause

On ELF the guard leaves out third-party code by name, and only the providers' (AWS-LC) names were known. A board or
test that links a peer beside Cerid's code failed on the peer's own dispatched code. In the release tree that covered
seven images and 1,350 failures: crd-crypto-board (BoringSSL, OpenSSL), crd-hesap-erasure-board and its ISA-L tests,
crd-hesap-raptorq-board and its peer tests (nanorq and the raptorq crate), and crd-msquic-quic-peer and -board
(msquic, OpenSSL). The last batch saw only the first image, because the output stops after 60 failures.

## Landed (ADR-0134 §6, amended)

- `cmake/CrdSimd.cmake` `_crd_isa_peer_code`: each image's static link closure, walked once per target. It collects
  peer targets (their archive or objects), imported static libraries and archives named by path (ExternalProject and
  Cargo outputs). A shared library ends the walk. The manifest gets one `peer <image> <archive>` line for each, on ELF
  platforms only, because a map image already names each function's archive.
- `scripts/check-isa-isolation.py`: `archive_functions` runs `nm` once per archive. `left_out` gives an ELF image the
  providers' functions plus those of its own peer code. Another image's peers are never left out, so the shared-COMDAT
  class stays judged.
- `scripts/isa-isolation.json` `toolchain-cpu-model-xgetbv`: libgcc's `__cpu_indicator_init`. nanorq's
  `__builtin_cpu_supports` links it from libgcc, and it reads XCR0 only after CPUID reports OSXSAVE.

## Evidence

- linux-gcc-release (crypto, erasure, RaptorQ and msquic peers on): before, 1,350 failures in 7 images. After: PASS,
  with 157 kernel objects, 89 general objects, 2,171 IL objects and 309 images judged.
- Teeth: the same manifest without crd-crypto-board's four peer lines fails 198 times, all in that image. AWS-LC stays
  left out everywhere.
- linux-gcc-public-checks (every peer option) configures with 68 peer lines: OpenSSL, BoringSSL, ngtcp2, nghttp3,
  picoquic and picotls, nghttp2, MLSpp, Cap'n Proto, the Cargo crates and the hesap peers. win-debug configures with
  no error.
- New case `test_peer_code_is_left_out_of_its_own_image_alone`: the manifest lines, one `nm` per archive, unbuilt and
  function-less archives, and a peer routine that passes in its own board and fails in another image. All isa cases
  pass.

## Next

1. ngtcp2's migration case: its base rate on main's peer against this one (full runs), traced if it recurs.
2. The bulk gap against msquic: a fresh client profile at 1 MiB windows for its next per-packet cost.
