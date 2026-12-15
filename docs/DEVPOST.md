# KEEL — Intelligence without interference

**Category:** Robotics & Medical
**Repository:** https://github.com/ri25-cmd/keel
**Tagline:** Workload-level CPU contracts for Physical AI on QNX 8.0.

> Every number below comes from a real QNX 8.0 run committed in `results/raw/` (summary: `results/SUMMARY.md`).

## Inspiration

QNX ships the samples that put AI on a robot: `ai-camera-app` (TensorFlow Lite on the QNX Sensor
Framework), `pytorch_classifier_example` and `hailo-object-detection`. The next question every
robotics team asks is what happens to the balance loop when that inference runs on the same chip.

AI runtimes are thread pools that grow, while QNX 8.0's controls work per thread:
- QNX 8.0 does not include adaptive partitioning.
- `SCHED_SPORADIC` budgets **threads**, not workloads.
- A budget sized correctly for a 2-thread pool becomes 4× that budget once the pool has grown to
  8 threads, and the control loop underneath starves.

Priority is the usual answer, and it protects exactly one task: the one at the top. A robot has more than
one deadline. Our safety monitor runs at priority 20, below the AI, so even with the controller placed first,
the monitor is the one that starves. Several entries here point at the same gap; *Balance Bot* lists
"adaptive partitioning: give the AI a guaranteed CPU budget" as its next step. KEEL is that layer, built only
from QNX 8.0 primitives.

We wanted the robot's computation to have the same property as its mechanics: a load limit that
holds no matter what is added on top.

## What it does

KEEL turns QNX's per-thread sporadic scheduling into a **per-workload contract**, applied to
unmodified processes.

- **Admit.** `echo "contract name=perception role=ai prio=40 limit=60% period=10ms" > /dev/keel`.
  KEEL accepts the contract only if every reserve below it still fits within an explicit
  utilisation bound. Otherwise the `write()` fails with `ENOSPC` and the arithmetic is kept for
  inspection.
- **Enforce.** Every 20 ms, KEEL discovers the workload's threads and divides its budget across
  them as `SCHED_SPORADIC` budgets. New threads are absorbed and the total stays constant.
- **Observe.** Every 250 ms, KEEL measures each workload's CPU share from per-process CPU clocks.
  A starved reserve names the workload that took its CPU. `cat /dev/keel` shows the live table.

It ships as a product, not just a demo:
- `keel-run perception ./detector …` starts an **unmodified** program under a contract (it attaches its own
  pid, then `exec`s), and `echo "attach perception <pid>"` adopts one that is already running.
- `tools/keel-admit` checks a contract file on the development host. It compiles keeld's own source, so the
  parser, admission test and budget split are the code that runs on QNX. It exits 1 on a refusal, so a
  contract change that would starve a reserve can fail CI.
- `/dev/keel` is root-only (0600), or one group with `-g`, because it changes other processes' scheduling.

The demo is a cart-pole balanced at 200 Hz by an LQR controller on QNX, with an AI perception pool
growing from 2 to 8 threads beside it. The same binaries, seed and workloads run under four
arrangements: control-first, priority, native-sporadic and KEEL.

## How we built it

- `qnx/keeld.c`: the contract daemon, which is also a **resource manager**
  (`resmgr_attach`, `iofunc_*`, `dispatch_*`) serving `/dev/keel`.
- **Thread discovery** through `/proc/<pid>/ctl` with `devctl(DCMD_PROC_TIDSTATUS)`.
- **Enforcement** with `SchedSet(pid, tid, SCHED_SPORADIC, …)` on another process's threads.
  keeld itself runs `SCHED_FIFO` at priority 62 on an absolute `clock_nanosleep` grid.
- **Measurement** with `ClockId(pid, 0)` and `clock_gettime`, plus keeld's own CPU cost.
- **Closed loop.** The plant (`keel_plant.c`, priority 63) and the controller (`keel_ctl.c`)
  communicate through QNX message passing (`name_attach`, `name_open`, `MsgSend`/`MsgReceive`),
  not the network stack.
- **Tooling:**
  - `experiment/keelprobe.c` is a feasibility probe (hogs, growing pools, CPU-share meter).
  - `experiment/infer.c` is a second governed workload: a dense neural-network pool doing real
    matrix work per frame, with no KEEL code in it (`WORKLOAD=infer`).
  - `host/ui/compare.html` replays two recorded runs side by side on one `CLOCK_MONOTONIC`-aligned timeline.
  - `tools/target.sh probe | matrix` runs the whole experiment unattended and fetches the raw files.
  - `host/plant.mjs` and `host/ui` form the engineering workstation.
  - `tests/` holds Linux unit tests of keeld's logic against stand-in QNX headers.
- Built with `qcc -Vgcc_ntox86_64` from QNX SDP 8.0 and run on QEMU x86_64 created by `mkqnximage`.

Every API, with its file and line: [docs/QNX_APIS.md](QNX_APIS.md).

**Disclosure:** KEEL was built by the entrant with Claude Code as an AI coding assistant.

## Measured results

**Headline:** on QNX 8.0, a controller with top priority *alone* still lost the machine: the growing AI pool hung the
target in 2 of 2 attempts. **Priority plus one KEEL contract** held the pole in 3 of 3 runs, with 4–7 missed deadlines in about 8,000
(under 0.1 %), 0.8–1.1 % monitor misses, and the same AI throughput as native per-thread budgets (8,530–8,938 against
8,602 frames/s), at 0.10 % overhead.

QNX 8.0.0 x86_64, 2 vCPUs, QEMU/KVM (`tools/boot-vm.sh`). The same binaries, seed and unmodified neural-network
pool (`experiment/infer.c`) in every run. The pool grows from 2 to 8 threads, at prio 40. The controller (200 Hz)
runs at prio 30 and the safety monitor at 20. This is a hackathon-scale evidence set: 1 to 2 runs per condition.

| Condition | Pole | Longest controller gap | Monitor deadlines missed | AI CPU (mean) | NN frames/s at 8 threads |
|---|---|---|---|---|---|
| native sporadic (6 ms / 10 ms per thread, right for 2 threads) | **fell at 9.7 s** | **31.0 s** | **91.9 %** | 82 % | 8,602 |
| KEEL (one 60 % contract, re-divided per thread) | **held**, 2 / 2 runs, max tilt 2.1° | 54 ms | **1.7 %, 3.2 %** | 80–81 % | 5,911 – 6,653 |
| **KEEL + controller at prio 50** (3 runs) | **held 3 / 3** | **9–13 ms** (4–7 / ~8,000 deadlines missed) | **0.8–1.1 %** | 81 % | **8,530–8,938** |
| control-first (controller at prio 50, AI uncapped) | target hung, 2 / 2 attempts: network and disk starved (observing keeld's blocked telemetry may have contributed) | | | | |

- **Premise test (R5, native QNX, no KEEL):** the victim's share is 35–50 % with 2–3 threads and **0.0 % from the
  4th thread** on. New threads inherit the per-thread budget (R6), so the aggregate escapes.
  Raw log: `results/raw/probe-20261215T155126.txt`.
- **The bound holds as the pool grows:** under KEEL the AI's CPU was flat at 77–83 % from 3 to 9 threads. That figure
  is the 60 % contract above the other workloads, plus idle CPU used at low priority (a budget is a ceiling, R3).
- **The cost:** NN throughput fell by 23 %. The controller, running *below* the AI, missed 31 % of its 5 ms
  deadlines, yet still delivered about 120 commands/s, and the pole held.
- **Enforcement delay** from a new thread's creation to keeld's `SchedSet` on it: median 5.9–12.8 ms, maximum
  17.5–19.7 ms.
- **keeld's own CPU cost:** 0.17–0.21 % of the machine.
- **Negative result, kept:** a 2 ms contract period made things worse (the pole fell at 21.5 s).

## Challenges we ran into

- **The experiment took down our own tooling.** On QNX, an uncapped FIFO-40 pool starved our orchestration shell,
  the default sshd and the disk and network drivers' interrupt threads. Orchestration now runs at prio 60 (QNX `on -p`)
  with a prio-62 management sshd, records into `/dev/shmem`, and has a watchdog. The uncapped baselines still hung
  the target, and we report that instead of hiding it.
- **Real headers found two porting bugs** that the Linux stand-ins had hidden: `RESMGR_OCB_T` is `void`, and sockets
  need `-lsocket`.

- Proving the premise before building on it. The `keelprobe` experiments (R1–R8) check whether
  sporadic budgets can be set on another process, whether new threads inherit them, and whether
  native sporadic scheduling already holds a group budget. The decision rules were written before
  any run.
- Making the comparison fair: identical binaries, seed and initial tilt; keeld runs in every condition
  (observe mode outside KEEL), so measurement overhead is identical; and the native-sporadic budget is
  derived from the target's CPU count so that, at 2 threads, native and KEEL give each thread exactly the
  same budget (6 ms / 10 ms on 2 vCPUs). They diverge only because the pool grows.
- Keeping the network stack out of the control path, so a result can't come from `io-sock`.

## Accomplishments that we're proud of

- A contract interface that is just a file: `echo` to admit, `cat` to inspect, and `ENOSPC` when
  a contract doesn't fit.
- Neither the controller nor the AI process is modified or relinked.
- Every claim is tied to a raw file in the repository, with the limitations stated beside the
  results.

## What we learned

- On QNX 8.0, per-thread budgets are a strong primitive. A workload is a different unit, and the
  gap between them is where mixed-criticality systems fail.
- A utilisation-based admission test is necessary but not sufficient for fixed-priority SMP
  scheduling. Evidence that reserves were met has to come from measurement.

## Limitations (stated, not hidden)

- **No safety certification is claimed.** KEEL is research infrastructure, not a certified
  component.
- **The guarantees are derived, not absolute.** The controller is protected only if all work above
  it is under contract. Interrupt and kernel time are not accounted for. Under QEMU, the host can
  take CPU away from the guest.
- **Admission is a utilisation test with a margin**, not a schedulability proof.
- **Thread discovery uses `/proc`**, which QNX documents as a debugging interface. A new thread can
  run on its inherited budget for up to one 20 ms discovery period.
- **Per-thread budgets are floored at 200 µs.** Very large pools therefore exceed the contract,
  and telemetry shows it.
- **Work done by servers such as `io-sock` on a client's behalf is not billed to that client.**
- **The plant is simulated.** The controller, its scheduling and its timing are real QNX.
- **Release** restores threads to `SCHED_FIFO` at the contract priority, not their original policy; at most
  64 threads per workload are governed.
- **Unverified until the first QNX run:** `/proc/<pid>/ctl` for `DCMD_PROC_TIDSTATUS`, whether
  `procfs_status.priority` is base or boosted, `SchedSet` on other processes needing only root,
  `sched_ss_max_repl = 8`, `ClockId(pid, 0)`, and `resmgr_msgget` beyond `msg_max_size`.

## What's next

- Replace `/proc` polling with a QNX event-driven hook for thread creation.
- Bill server work back to the client through message-passing priority inheritance.
- Run the `ai-camera-app` TensorFlow Lite sample, unmodified, as the governed workload on a
  Raspberry Pi 5.
- Add a schedulability analysis alongside the utilisation check.

## Links

- Repository: https://github.com/ri25-cmd/keel
- Video: https://youtu.be/NVNUTch_5-g
- Codelab: [docs/CODELAB.md](CODELAB.md)
- Architecture: [docs/ARCHITECTURE.md](ARCHITECTURE.md)
