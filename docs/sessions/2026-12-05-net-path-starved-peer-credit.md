# 2026-12-05: NET-PATH, the written ACK rule's last two reds read to causes, both present on HEAD

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), bulk gap batch one of two. User decision on record (2026-11-01): "I WANT
NET DONE PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" WSL2 here (linux-gcc-release); no cloud machine. **CI:**
nothing to fix: 47460233964 passed; 47478713343 has no failed job (16 running). No engine change landed.

**Written rule on the ordered fixture.** The held arm, rebased (its PTO hunk is on main), gives the same four results:
executor 98.98 against 111.26 MB/s, asking 98% row, SCReAM red, multipath green. A one-binary toggle between the rules
and a nudge sweep (path buffer + k datagrams, first handover + 7k ms, k 0 to 9) read the two unread reds.

**Asking row (observed).** The 200 ms row's sender sits on stream credit for about 0.3 s after a loss: it said it was
blocked at 2,588,683 while the server's read waited on a gap; the answer raised the limit by the 7,145 bytes read
since, the repair then let 486,798 more be read, short of the half-window step, and the next update waited for the
next repair. The same pin shows in plain runs on both ACK rules (HEAD's plain `sc` 2,583,691 equal to its read at
3.0 s), so the 98% check compares a stalled run with an unstalled one. Means over 10 nudges, plain/asking: HEAD
1,037,967/1,066,240, the arm 1,052,436/1,049,962 (k 0 and 1 at 0.978 and 0.976).

**Starved-peer prototype (held).** A peer answered with less than half a window since its block is told each eighth
read until half has reached it. Old rule, then the prototype, 200 ms means: plain 1,037,967 to 1,059,550, asking
1,066,240 to 1,065,117; 2.5 MB/s rows within 230 B/s; others equal. Held: the asking row's `server_acks * 4 <= off`
check goes red (780 of 3,016; IMMEDIATE_ACKs 12 to 73), since each credit-limited burst's end sends one (the
"last data queued" rule, which reads credit-blocked as application-limited). An unbounded first shape read 1,068,630
and 1,072,679 but 111 IMMEDIATE_ACKs. Its stream-set continuation has no teeth (passes on the old rule: that window
is paced at its maximum, so eighth steps apply anyway), its fuzz model is not yet built, and it changes the `tuned`
sub-case's expectation.

**SCReAM handover.** Observed: HEAD's blind run reduces twice (3,145 and 3,215 ms), the arm's once (3,161); HEAD's
client takes an ACK of 2,395 riding the server's probes at 3,145; the arm's server probes at 3,089 (seen with an ACK
in a variant that forced one into probes, whose results matched the arm's to the byte). Inferred: the first HEAD
reduction is for delay (a stale sample), and where the arm's probes landed. HEAD itself is
red at seed 2 with the handover 7 to 35 ms later (gaps 8,036 to 14,257 bytes against the 31,250 asked); every row is
bimodal (about 11 KB or about 72 KB). Blind gains 41 KB on the arm's mean, aware loses 0.2%. The margin stays.

**Executor.** HEAD's own jittered/exact ratio is 0.889 just below the exact rate's step, so no fixed-window sweep at
90% is green on HEAD; the item becomes the jittered-host gap (a 5% jittered 1 ms host at about 89% of exact).

Arms kept outside the tree: `~/cerid-track-c-build/arms/2026-12-05-ack-written-rule-v3.diff`,
`2026-12-05-window-starved-peer-v1.diff`, traces in `batch-traces-full.diff`.

## Next

1. CI: 47478713343's running jobs; in the first run holding them, the ring case on TSan, the board check's time on
   hosted public-checks, win-debug-scalar's DX12 curve case.
2. Bulk gap batch two: re-apply the window arm; count IMMEDIATE_ACKs per call site and MAX_STREAM_DATA frames on the
   old rule and both shapes; the fewest follow-ups per block that clear the stall; read the pinned draft section
   before touching the "last data queued" trigger; then the written rule (flag deleted, lost-report case reshaped
   with teeth, the design doc's 5 to 8% re-measured), the second 1 MiB run, a lossy netem row and the split row;
   `pace` only above 3% of the client.
3. Rotation items, the startup-loss chain and BBR as carried in the
   [last note](2026-12-05-net-path-fixture-arrival-order.md); the jittered-host gap; SCReAM's seed 2 rows on HEAD.
