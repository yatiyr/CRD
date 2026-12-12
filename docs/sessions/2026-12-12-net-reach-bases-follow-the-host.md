# 2026-12-12: NET-REACH, ICE's bases follow the host's addresses

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach), slice 11. Contract: [S84](../design/network-foundation.md#host-watch)
("What uses it: ICE", decisions 4 to 8). Follows the [host watch](2026-12-12-net-reach-host-watch.md).

**CI first.** Nothing from this track: every failed job of 48990745124 (deb53aea8) fails only the three register
tests (the Darfur renewal's sunset). Neither the UN Digital Library (newest S/RES/2840) nor the Official Document
System has S/RES/2841 (2026) yet, so the guard stays red by design.

## What landed

- `IceHostConfig::watch`: the watch's handle joins the loop's wait (`MultiplexHandler::wait_handle` and `on_wake`,
  `IoLoop::wait`, `SocketSet::wait_readable` with one more source); the host reads it only after a notice.
- `IceHost::on_addresses`: a base whose address is gone, unusable or without carrier is lost. Deprecated addresses,
  incomplete reads and wildcard sockets keep their bases.
- On a loss: `IceAgent::lose_base` fails the pairs on it, so consent ends at once. A selected or nominating pair there
  fails the session with `BaseLost`. `IceGatherer::lose_base` ends the base's bindings and `SendQueue::discard` drops
  what was queued for its socket. When the address returns, the next generation takes the base again.

## Evidence

- Focused tests (`[ice]`, `[ice-gather]`, `[ice-host]`, `[io-loop]`, `[host-watch]`, `[net-reach]`): 126 cases pass on
  win-debug, linux-gcc-debug, linux-gcc-release and linux-clang-tsan.
- All 16 `[.netns]` cases pass under `unshare -Urn` on the three Linux lanes. On veth pairs, `ip addr del` fails the
  session through the kernel's notice; after `ip addr add`, a restart completes over the same socket. A veth peer
  taken down then fails that generation, and the base is restored when the peer comes back up.
- A degraded watch is read at the turns on Windows and Linux.
- 18 mutations, each failing a case:
  - the agent: a nominating pair's two flags, the selected index's re-find, `find_base` skipping lost candidates, the
    nomination wait's restart;
  - the gatherer: the first-ended and observed-address rules;
  - the host: deprecated, incomplete and unusable reads, `socket_of`, the gatherer call, `discard`'s call, STUN
    dropped on a lost socket, the wildcard base;
  - the loop: `discard`'s rotate, the set's `also_ready`, and `on_wake`.
- `crd-fuzz-net-ice-host` reads A's addresses with a base missing or both. Its oracles: exactly that base lost, no
  consent and nothing sent there, and a restart refused on it. The new seed is `moved`. libFuzzer: 595 s, 33,526
  executions, working corpus 6 to 849 units, no finding.
- Board (linux-gcc-release, MiB per CPU-second at both ends, best round; HEAD / 20b597250 interleaved):
  - 1 MiB guarded by 64 sessions: 809/851, 865/887, 852/843, 856/872.
  - 1 MiB unguarded: 854/849, 882/877, 872/854, 864/863.
  - 64 KiB fixed: guarded 513/512 and 520/524, unguarded 514/514 and 530/542.
  - Runs 1 and 2 (5 rounds) put guarded 1 MiB past 2%, but run 1 was disturbed (the baseline's median was 463). The
    7-round runs 3 and 4 are within 2%. The only added per-turn code is two null checks and one virtual call per wait.

## Next

An added address takes a free socket slot, is bound, gathered and trickled to sessions still gathering (decision 7),
with the set's slots provisioned at construction and the board run before it lands.
