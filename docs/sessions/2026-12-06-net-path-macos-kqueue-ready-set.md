# 2026-12-06: NET-PATH, the stream host's ready set on kqueue, and a paused slot's reset out of epoll

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's other slot (the
[Prague creep note](2026-12-06-net-path-prague-creep-cycles.md)'s Next 4, now that the macOS lane is green). User
decision (2026-11-01): "I WANT NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" This PC only (WSL2
linux-gcc-debug, win-debug); no cloud machine. **CI:** nothing to fix: 47651431097 is still a queued preflight,
47665208611 pending.

**Linux defect found and fixed (798938ea).** epoll reports an error or hang-up whatever a registration asks, so a slot
paused with no interests stayed in the set and its peer's reset ended every later wait at once with a report of
nothing (a new case: 3 of 3 twenty-millisecond waits returned in 0.8 to 1.7 us on HEAD). A paused slot now leaves the
set and is added back when it resumes, as the Windows port, AFD's poll and the poll set already behave; the header
states that a paused slot reports nothing, its error or end included, until it resumes.

**macOS ready set (61e6e109).** The stream host's set on macOS was a dense `poll` set, O(live connections) a wait; it
is now a kqueue of its own (`queued()` true): read and write filters per socket carrying the token, added and enabled
as an interest is gained (a touch that re-reads the socket), disabled as it is lost (which dequeues what it held). A
wait looks without waiting; with nothing queued it sleeps beside an `EVFILT_TIMER` of the time left
(`NOTE_NSECONDS | NOTE_CRITICAL`) in the same kqueue; the timer a socket's wake leaves is deleted by the next look, and
a refused timer falls back to `kevent`'s own timeout. The poll set is now Windows' fallback alone. Read in XNU's
source before writing: `knote_enqueue` requeues at the tail (rotation), `EV_DISABLE` dequeues, `EV_ENABLE` queues an
active knote, and `poll` registers no filter for an entry with no events, so it never reports that entry's hang-up:
the old note's "entry of no interest woken by its hang-up" is not a macOS behaviour, and `sleep_native`'s comment that
claimed it is corrected.

**Evidence.** A new case (every host): a wait a socket woke leaves a later look that does not wait, with room for one
report, that report once its timer is due, and a later idle 60 ms wait its full time (its teeth on macOS unshown).
linux-gcc-debug: poller, QMux and stream socket cases 91 of 91 twice; win-debug: 76 of 76 twice on each arm
(notifications, `afd`, `CRD_NET_STREAM_QUEUE=0`); the 20 ctest guards pass.
macOS: the four touched sources syntax-checked as Darwin (clang 18, `-Wsign-conversion`, a stub `sys/event.h` with
Darwin's `struct kevent`), the kqueue branch confirmed preprocessed in. The macOS runner is the set's only proof:
the complete run dispatched on this note's commit, read first next batch.

## Next

1. CI: the macOS lane of the complete run dispatched on this push (the kqueue set's first run), then 47651431097 and
   47665208611. Fix every red first.
2. Regression, a new oracle only, rule and prediction first (the DS note's Next 3): own-head stands plus a reading
   that teaches the 1 MiB row 125,000 to 140,000 before its queue overflows, with its gates; the grid and the stamped
   1 ms row; the trace's `A` events attributed to the sender and the short instants checked against credit stalls.
3. ACK_FREQUENCY default: why asking starts Prague's creep earlier (7 of 442 cycles against 2 of 448); BBR's larger
   window asking; the grid's `ack_every` arm; a late-reported mark's datagram traced; a board round; the CPU clause.
4. Startup chain and the DS note's Next 4-5, carried as listed there (BBR one in three).
