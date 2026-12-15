# KEEL experiments

All runs use QNX 8.0 x86_64 under QEMU/KVM, as root. Record the vCPU count, the QEMU command
line and the host load with every result. Raw output is kept unmodified in `results/raw/`.

## Part A — native feasibility (`keelprobe`, no KEEL). Decides whether KEEL's premise is true.

The "victim meter" is `keelprobe hog 2 10` (pid V), measured with `keelprobe share V`. Its share
is exactly the capacity that higher-priority work leaves free. That lets us measure what is
**left for others**, not just a cap.

| Run | Question | Pass rule |
|---|---|---|
| R1 | Can `SchedSet(SCHED_SPORADIC)` be applied to another process's threads, and does it hold the victim's share? | victim gets ≈ 100 − 2×30 = 40% (±5) after `cap`; ≈ 0% before |
| R2 | Do budgets persist after the process that set them exits? | R1 already shows this: `cap` exits first |
| R3 | Does spare CPU still go to the capped process at its low priority? | capped hog alone gets > 90% |
| **R5** | **Native sporadic with a growing pool:** do new threads inherit SPORADIC, and does the victim's share collapse as the pool grows? | Record the `create,…,policy=` lines and the victim share for 2→8 threads. **KEEL's premise holds only if the share falls as threads are added.** |
| R6 | After an external cap at 2 threads, do new threads inherit the cap or escape it? | as R5 |
| R7 | Does re-applying an identical budget leak CPU? | victim share within ±3 points of R1 while `recap … 100 Hz` runs |
| R8 | The same on 1 vCPU | R1, R3 and R5 repeated |

**Decision rules:**
- If R1 fails, abandon KEEL and switch to Deadline-First perception.
- If R5 shows that native sporadic already holds a group budget, the central claim is false. Report that and narrow KEEL to admission control plus evidence.
- If R7 shows a leak, keeld must touch only threads whose budget changes. It already does; the README will say why.

## Part B — the four-way comparison (`tools/target.sh run <condition> 40 <seed>`)

Identical binaries, seed, initial tilt and workloads in every condition:
- the plant (prio 63);
- the controller (200 Hz, 1 ms per cycle);
- a safety monitor (prio 20, 50 Hz, 2 ms per cycle);
- an AI pool (prio 40) that grows from 2 to 8 threads.

**Conditions:** control-first, priority, native-sporadic, keel.
**Repeats:** at least 5 per condition, seeds 1–5.

| Metric | Source (raw file) |
|---|---|
| Balance held / lost, time lost, max \|θ\| | plant `*.json`, `*.csv` |
| Controller deadline misses, longest command gap | plant `*.json` (from `keel_ctl` and the plant's own arrival log) |
| Monitor deadline misses, % of periods | `*.monitor.csv` |
| AI useful throughput (work units/s) and thread creation times | `*.pool.txt` (`work,…` and `create,…`) |
| Per-workload CPU share, keeld's own CPU (`selfCpu`) | `*.keeld.jsonl` window lines |
| Enforcement delay = `apply` time − `create` time for each new thread | `*.keeld.jsonl` `apply` events against `*.pool.txt` `create` lines (same monotonic clock) |
| Budget overshoot = AI share above its limit while a reserve is starved | `*.keeld.jsonl` |

The network stack is not in the control path: the plant runs on the target and the controller
reaches it by `MsgSend`. Telemetry to the host is used only for display and never decides a
result.

## What the admission check is

It is a capacity check, not a schedulability proof. For every reserve it requires that the
contracted demand at or above that reserve's priority fits within `u × CPUs` (default u = 0.9).
That condition is necessary but not sufficient for fixed-priority scheduling on SMP. The
evidence that reserves were met comes from the measurements above, not from the arithmetic.
