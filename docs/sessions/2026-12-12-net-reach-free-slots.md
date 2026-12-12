# 2026-12-12: NET-REACH, free slots in the socket set

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 12, first half. Contract: [S84](../design/network-foundation.md#host-watch)
decision 7 and "Free slots". Follows [bases follow the host](2026-12-12-net-reach-bases-follow-the-host.md).

**CI first.** Nothing from this track. Every red job of 48990745124 (deb53aea8) fails the three register tests and the
one CTest skips after them (`crd-comply-sanctions-imported`, Not Run). S/RES/2841 (2026) is still not in the UN
Digital Library (its newest record, 4135476, is S/RES/2840), so the register guard stays red by design.
49001966209 (f0c0842b8) was cancelled, superseded by 49005625531 (queued).

## What landed

- `DatagramSocket::is_open` (UdpSocket's own): a closed socket of a set is a free slot.
- `SocketSet::features()` and `wait_readable` leave free slots out. A set of real sockets plus slots still waits in
  one host wait.
- `IoLoop`: storage for a free slot is provisioned at construction, and each turn looks at the slot once. A slot that
  opens in place is taken up (`sockets_opened`) only from storage the loop holds, else refused (`sockets_refused`).
  A socket closed in place becomes a free slot again.
- A set with no open socket waits on the other source or for the time; Windows' wait sleeps when it has no handle.
- `SendQueue` reserves no share for a socket that a flush with work finds closed. `held()` now makes one pass.
- `QuicClient` (`QuicHost::socket_open`), `QuicServer` (preferred address) and `IceHost` (`slot_free`) refuse slots.
- `quic_board.py --free-slots N` / `crd-quic-board --free-slots N` (this tree's arms only).

## Evidence

- `[free-slot]`: 3 new cases. A follow-up commit adds: a plain loop's socket reopened coalescing or lending (taken
  up into null storage before the fix), waits with two open sockets plus a slot, and a set or loop with nothing open. The send queue's shares and the client and server refusals were added to existing cases.
  Results: win-debug passes `[io-loop]`, `[ice-host]`, `[quic-client]`, `[quic-server]`, `[udp]`, `[ice]` and
  `[host-watch]`. linux-gcc-debug, linux-gcc-release and linux-clang-tsan pass the same suites, plus
  `[ice-gather]` and `[net-reach]`. The 16 `[.netns]` cases pass under `unshare -Urn`. The cases that fail outside
  `unshare` are those same `[.netns]` cases.
- Sixteen mutations each fail a case:
  - SocketSet: the wait counts slots; features count slots.
  - IoLoop:
    - no train storage for a slot;
    - the mask is not refreshed;
    - a closed slot counts as an error;
    - a closed slot is read;
    - a refusal is not kept;
    - `receive_bytes` is ignored.
  - IceHost: a slot is served.
  - Client and server: a slot is opened on; a server prefers a slot.
  - SendQueue: an idle socket is owed a share; a socket's own share is counted against it.
  - Follow-up: trains judged by config, lent judged by config, nothing open returns at once.
- Board: linux-gcc-release, MiB per CPU-second at both ends, best of 5 interleaved rounds. HEAD / f0c0842b8.
  - First pass, 3 free slots, 64 KiB fixed: 504/510 and 504/517 (-1.2%, -2.5%). The cause: the shares kept for the
    closed slots, so 36.4 datagrams went per send message instead of 38.9. Fixed by the idle shares, which are read
    only on a flush with work.
  - After the fix:
    - 64 KiB fixed: 514/499 and 505/501.
    - 64 KiB fixed, 3 slots: 521/521 and 500/496.
    - 1 MiB: 861/853 and 855/870.
    - 1 MiB, 3 slots: 840/848 and 863/846.
    - Guarded by 64 sessions, 3 slots (before the read-on-work refinement): 851/849 and 875/853.
  - On the final tree: guarded by 64 sessions with 3 slots, 846/862 and 882/864. 64 KiB fixed with 3 slots, 520/513
    and 519/517.
  - Every row meets the two-run 2% rule.
- `IceHost`'s routing and consent claims on a slot hold by its code. No session exists in the case, so only naming
  and `add()` are proven there. The fuzz oracles come with the slice that opens a slot.

## Next

The IceHost opens a free slot for an address it gains (S84 decision 7). The steps:

- `DatagramSocket` opens in place with the set's options; `ice_open_sockets` fills the rest as slots.
- The candidate goes through `ice_host_candidates`, with a unique local preference in each session.
- It is trickled to the sessions still gathering, and the gatherer adds the base.
- Proof: a namespace veth address, the fuzz oracles, and the board.
- Open decisions:
  - `ice_open_sockets` may bind all four slots, leaving none free. When a lost slot may be reused needs a rule.
  - A slot may open without ECN or DF while live connections rely on them.
  - A tentative IPv6 address is not a candidate until DAD ends (`ice_host_candidates`). The Changed read retries it.
  - Sessions with no gatherer need a rule.
