# 2026-12-06: NET-PATH, is the coarse host's runaway-window rate real? A shared-bottleneck oracle before any rule

<!-- doc-role: evidence -->
> Dated evidence; no live status. Current work: [ROADMAP](../ROADMAP.md); current rules: [AGENTS](../../AGENTS.md).

Row: [NET-PATH](../ROADMAP.md#slice-net-path), the rotation's startup-chain batch (the
[runaway note](2026-12-06-net-path-window-runaway-750.md)'s Next 3). User decisions on record: "I WANT NET DONE
PROPERLY AND GOLD STANDARD AND WITHOUT ANY DEFERS!" (2026-11-01); "approve the downloads we need to do everything
properly, I will contect a lawyer later! DO NOT BLOCK ANYTHING CONTACTING A LAWYER IS ... HARD! I WANT NETWORK PART TO
BE COMPLETE AND PROPERLY DONE AND GOLD STANDARD AND ELITE" (2026-11-01). WSL2 linux-gcc-release; no cloud machine.
**CI:** nothing to fix: 47639041061 has 4 jobs running, none failed; 47668094613 and 47651431097 are still queued in
preflight; 47681583044 is pending.

**Why an oracle first.** Arm G (the window grows only while a flight reached half of it) lands the coarse hosts'
rates near the exact-timer host's (1 ms host at 1 Gbit/s, 10 ms one way, 256 KiB: 66.3% against 65.0; NewReno 500 us
rows at 20 ms one way: 59.6 and 57.6 against 51.9 and 50.8) where HEAD reads 85 to 94%, with fewer drops. Whether
HEAD's rate is a real gain (the train cap, taught by losses, is a burst control that serves the path better than
NewReno's halving) or the runaway (a window no loss reduces, which takes more than its share from a competing flow) is
not measured. A second variant of G on the same rows would not answer it.

## Rule, gates and prediction (fixed before any run)

- **S (share oracle).** Two flows of one controller through one 1 Gbit/s, 256 KiB drop-tail link for 10 s, one way 10
  and 20 ms: the first on a 500, 750 or 1,000 us host (HEAD, then arm G), the other an exact-timer host; controls two
  exact hosts and two hosts of the same turn half a turn apart; NewReno and CUBIC. Read the first flow's share and the
  link's use, in thousandths. Classing rule: a HEAD row whose coarse flow takes more than 550 (the even band of the
  1 ms share case) beside the exact host is the runaway, and HEAD's solo rate on that path is not a bound any arm must
  keep; a row at or under 550 leaves HEAD's solo rate standing, and G's loss of it there is a regression.
- **P (peaks, unwrapped).** The runaway note's table (1 Gbit/s, one way 10 and 20 ms, 256 and 512 KiB, turns exact,
  50, 250, 500, 750 and 1,000 us, both controllers), HEAD and G, printed one line a flow: rate, drops, cuts, end and
  peak window.
- **T (trace).** Per round on NewReno 500 us, 20 ms one way, 256 KiB, HEAD and G: window, the round's largest flight,
  which hold acted (window, pacer), cuts and drops.
- **Prediction.** S: HEAD's coarse flows take 550 or more beside the exact host on the 20 ms rows (a window no loss
  reduces does not yield), G's take 450 to 550; the controls stay in 450 to 550. P: HEAD's 250 us rows peak over
  1 GB, G leaves them unchanged (outside `drained_turn()`). T: under G every cut binds the next round's flight (the
  window held a send within two rounds of each cut), under HEAD none does.
