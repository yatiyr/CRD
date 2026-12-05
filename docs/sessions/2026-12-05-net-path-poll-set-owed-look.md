# 2026-12-05: NET-PATH, the Windows poll set's short waits look once

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path); design: [stream host](../design/network-foundation.md#stream-host). The
rotation's other-item turn. User decision on record (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND
WITHOUT ANY DEFERS!" Ran on this PC (win-release, win-debug, win-asan, WSL2 linux-gcc-debug); no cloud machine.
**CI first:** nothing to fix: run 47478713343 has no failed job; it holds no TSan, public-checks or
win-debug-scalar job.

**Cause.** A wait under a timer tick reset the event, looked, slept and looked again. The first look covered sockets a
look saw ready (they set the event again only after the call that takes them) and new interests, on every short wait.

**Landed.** The event is auto-reset and taken before each look. A socket notes what a look saw ready (an error or end
every wait) and each interest it gains while watched; a recv, a send refused for room and an accept clear the note. A
tail looks before it sleeps only when the event was set or a note is owed; a failed look owes the next; each token is
listed once between looks; a borrowed listener's note is cleared when a set is made. `WSAEventSelect` records an event
that has already happened and sets the event object (its remarks; held for bytes and room on build 26300 by a
re-watched socket and a connection made under short waits only), so watching notes nothing. Long waits still sleep in
`WSAPoll`.

**Proof.** Two new cases and an extended second-poller case use 2 ms waits on every arm: bytes left unread, a partial
read, an interest already met, a re-watched socket, a paused slot's bytes, what a full report left out, a listener's
backlog until the last accept, a reused slot, a connection, a listener's second set, and the peer's end and a reset
before and after they are read (a follow-up commit). On `CRD_NET_STREAM_QUEUE=0`, dropping the look's notes fails 13
checks in 3 cases, the interest note 2, the listener's clear 2, and the error and end bit in `owed()` 8.

**Board** (thread cycles, a short woken wait after another; median of 10 interleaved rounds of 150 turns; temporary
bench as on 2026-12-03; HEAD and the change run alternately, three pairs; the first two "Change" runs are of the
code before the listener's clear and the listed mark, the third of the pushed code):

| Idle | HEAD | Change | Sleeping `WSAPoll` |
|---|---|---|---|
| 1 | 39,183 / 41,350 / 44,699 | 28,037 / 35,648 / 38,165 | 23,924 to 29,805 |
| 64 | 225,162 / 223,088 / 216,357 | 135,110 / 137,761 / 137,485 | 126,248 to 132,917 |
| 256 | 703,775 / 765,513 / 771,243 | 377,077 / 406,117 / 409,398 | 357,796 to 415,209 |
| 1,024 | 3,868,954 / 4,437,978 / 4,220,480 | 2,303,564 / 2,323,784 / 2,356,508 | 2,286,430 to 2,427,466 |

Long, ready and short-after-long rows stay within the pairs' spread. The wake at 1,024 idle comes 740 to 749 us after
the write (HEAD 724 to 783) against `WSAPoll`'s 19 to 21 us: the look follows the wake.

**Lanes.** win-release: poller and QMux cases on all three arms; win-debug: crd-net-tests 1,301 cases (1,293 pass, 8
skip) before the listener fix, then the poller cases, the stream arms and the guards; win-asan: both arms and the
default; linux-gcc-debug: the poller cases; LLVM 22.1.8 tidy clean and clang-format changing no added line, on the
final sources.

## Next

1. CI: run 47478713343's running jobs; in the first run that holds them, the ring case on TSan, the board check's
   time on hosted public-checks, and win-debug-scalar's DX12 curve case.
2. Bulk gap, next pair: the starved arm's send-buffer-limited ends counted apart (or a send buffer above the window),
   the unbounded shape's counts, the fewest follow-ups per block that clear the stall; then the written ACK rule (flag
   deleted, lost-report case reshaped with teeth, the design doc's 5 to 8% re-measured), the second 1 MiB run, a lossy
   netem row and the split row; `pace` only above 3% of the client.
3. Carried: the startup-loss chain's next turn (750 us and 500 us hosts' first slow start), BBR within its
   one-in-three rule, the jittered-host gap, and SCReAM's seed 2 rows on HEAD.
4. The rotation's other items: the poll set's first tail after a sleeping `WSAPoll`, its 1-idle timer cost and its
   wake latency; the macOS sub-millisecond waits; a coarse host's fair share; the single-datagram-loss response.
