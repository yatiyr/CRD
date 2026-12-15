# 2026-12-15: NET-REACH, no host spins on a connection's end

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-REACH](../ROADMAP.md#slice-net-reach). Design: [S87 decision 9](../design/network-foundation.md#turn-host).
Follows [the TURN host's streams under the fuzz target](2026-12-15-net-reach-turn-stream-fuzz.md).

- **CI:** nothing from this track. Every newly finished red (49370813573, 49361704803, 49356378314) is the Sudan entry.
- **Defect:** `socket_poller.hpp` promised the peer's end to every slot. Windows reports a hang-up whatever a socket
  asks; epoll and kqueue only to a reader. So a client's FIN woke every wait on all three Windows hosts while its
  connection waited for room alone, until the client read: a spin any client could start. A build 26300 probe found
  that `WSAPoll` gives POLLHUP alone for a FIN and adds POLLERR for a reset, that a notification sends HANGUP only if
  it is registered (ERR always), and that `select()` sees room and a reset, never the end.
- **Fix (decision 9):** the end goes to readers, as readable; an error goes to every interest. Notifications register
  HANGUP, and AFD asks DISCONNECT, only with a read. The poll set reports a lone hang-up to readers, keeps it owed
  after a read, and sleeps on its event while a hang-up no entry reads is seen. `StreamSocket::wait`'s poll fallback
  waits for room alone in `select()`.
- **Oracle:** the scripted end stays readable after it is read, as a socket's does, and a paused stream reports
  nothing. `spinning()` names what the last two waits reported unchanged, still unchanged. `crd-fuzz-net-turn-host`
  checks it after two asleep turns. Its first form, one turn, failed twice under libFuzzer. Each time the host had
  spent a connection's budget on messages it held (`stream_received` +8) and read the socket the next turn: the
  one-budget rule, not a spin. Both inputs are seeds. `thread_cpu_ns` is shared now, replacing two copies.

## Evidence

- HEAD, win-debug: the new poller cases fail 24 assertions on each arm (best, `afd`, `0`). Every wait after the end
  reported the connection within 40 us.
- Fixed: `[#test_stream_poller]`, `[#test_socket_poller]`, `[#test_stream_socket]` and `[#test_turn_host]` pass on
  all three arms on win-debug and win-clang-cl (no warning); qmux and websocket files pass on win-debug.
  linux-gcc-debug passes them, `[turn]` and the UDP ring files (five root-only `[.netns]` cases aside), plus the guards
  but Sudan's. linux-gcc-release (LTO) has no warning and passes.
- New cases: both pollers, end then reset or a reset alone (three quiet waits to time, a 200 ms wait under half in
  thread CPU, the end read on asking, room after the end waking the slot within a second once the peer reads, the
  reset within a second); one socket's wait, the same; the TURN host with its end unread and read behind 200 requests
  waiting for room (three asleep turns quiet, then every answer and a FIN).
- Eight mutants fail a case: HANGUP or DISCONNECT always asked, the poll set in `WSAPoll` beside a hang-up, a read end
  not owed, a hang-up as every interest, room hidden by a hang-up, the single wait in `WSAPoll`, a read without an
  answer's room. `a TCP write past the host's buffers is Busy` failed once on the best arm mid-batch (its fill never
  met Busy) and passed 50 runs in a row after.
- Fuzz (linux-clang-fuzz-search): seeds 17 and 29, 500 s each, 219,680 and 221,436 executions, no finding. The read
  without room fails under libFuzzer; its input passes on HEAD and is seed `3f235f8c` (25 inputs now). Read interest
  kept after the end survived 131,571 executions and is equivalent: it matters only while the connection is listed,
  and then the host is awake. Closing with messages waiting and a FIN with bytes unwritten fail the corpus; the
  other nine of the last batch's eleven mutants were not run again against the changed fixture.
- clang-tidy (LLVM 22.1.8) clean; clang-format changes no added line. Linux's epoll path is unchanged: no board.

## Next

The first macOS run of the new cases (kqueue). A client's end with answers waiting for room: drain them within a
bound before the FIN, not decision 8's reset. Then T13's bound on connections per source, the client over a stream,
TLS and DTLS.
