## Inspiration

Robots are starting to run AI models on the same chip as their real-time control. AI runtimes are **thread pools that grow**, but QNX 8.0's CPU controls work **per thread**:

- QNX 8.0 does not include adaptive partitioning.
- `SCHED_SPORADIC` budgets **threads**, not workloads. Every new thread arrives with a full budget of its own, so a budget that is right for 2 threads is 4× too much at 8.
- Priority protects exactly one task, the one at the top. A robot has more than one deadline: our safety monitor runs *below* the AI.

We measured this on QNX 8.0 before building anything. A native sporadic pool, sized correctly for 2 threads, drove another task's CPU share to **0.0 % from its 4th thread**, and the starved filesystem blocked a priority-63 writer for 87 s.

We wanted the robot's computation to behave like its mechanics: a load limit that holds no matter what is added on top.

## What it does

KEEL turns QNX's per-thread sporadic scheduling into a **per-workload CPU contract** for **unmodified** programs.

- **Admit.** `echo "contract name=perception role=ai prio=40 limit=60% period=10ms" > /dev/keel`. A contract is accepted only if every reserve still fits; otherwise `write()` fails with `ENOSPC` and the arithmetic is kept.
- **Enforce.** Every 20 ms, keeld discovers the workload's threads and re-divides **one** budget across them with `SchedSet(SCHED_SPORADIC)`. New threads are absorbed and the total stays constant.
- **Measure.** Every 250 ms, keeld measures what each workload actually received, using per-process CPU clocks. `cat /dev/keel` names the workload that took a starved reserve's CPU.

It is developer infrastructure, not a robot simulator:

- `keel-run perception ./my_app` puts an unmodified binary under a contract.
- `tools/keel-admit robot.conf` checks contracts on the host, before the target, with keeld's own code. It exits 1 on a refusal, so a bad configuration can fail CI.
- `/dev/keel` is root-only, because it changes other processes' scheduling.

**Priority decides who goes first. The contract decides how much the AI may take. You need both.**

## Measured results (QNX 8.0.0 x86_64, 2 vCPUs, QEMU/KVM)

Every run uses the same binaries, the same seed, and the same unmodified neural-network pool (3 dense layers, 256 wide), growing from 2 to 8 threads at priority 40. A 200 Hz LQR controller balances a cart-pole, and a safety monitor runs at priority 20.

| Configuration | Pole | Controller | Monitor deadlines missed | NN frames/s |
|---|---|---|---|---|
| Native sporadic, 6 ms / 10 ms per thread (right for 2 threads) | **fell at 9.7 s** | no CPU for 31 s | **91.9 %** | 8,602 |
| Controller at prio 50, AI uncapped (priority alone) | **target hung, 2 / 2 attempts** (network and disk drivers starved) | — | — | — |
| **KEEL, 60 % contract + controller at prio 50 (3 runs)** | **held 3 / 3** | **4–7 of ~8,000 deadlines missed, ≤ 13 ms gap** | **0.8–1.1 %** | **8,530–8,938** |
| KEEL, controller at prio 30, below the AI (2 runs) | held 2 / 2 | 31 % of deadlines missed | 1.7 %, 3.2 % | 5,911–6,653 |

- **The workload bound holds as the pool grows.** Under KEEL the AI's total CPU stayed flat at 77–83 % from 3 to 9 threads. That is its 60 % contract above the other workloads, plus idle CPU it uses at low priority (a sporadic budget is a ceiling under contention, not a cap).
- **Enforcement delay**, from a new thread's creation to keeld's `SchedSet`: median 6–13 ms, maximum under 20 ms.
- **keeld's own cost:** 0.10–0.21 % of the machine.
- **Admission refusal:** `keel-admit` rejects an extra AI contract with `control 0.20 + perception 1.20 + mapping 1.00 = 2.40 CPU > 0.90 × 2 CPU`.
- **Negative result, kept:** a 2 ms contract period performed worse (the pole fell at 21.5 s).

All raw logs, and every failed run, are in the repository: `results/raw/`, summarised in `results/SUMMARY.md`.

## How we built it

All of it is native QNX 8.0, built with `qcc` from SDP 8.0 (gcc 12.2, x86_64).

- `qnx/keeld.c` is the contract daemon and a **resource manager** (`resmgr_attach`, `iofunc_*`, `dispatch_*`) serving `/dev/keel`.
- **Thread discovery:** `devctl(DCMD_PROC_TIDSTATUS)` on `/proc/<pid>/ctl`.
- **Enforcement:** `SchedSet(pid, tid, SCHED_SPORADIC, …)` on another process's threads. keeld runs `SCHED_FIFO` at priority 62.
- **Measurement:** `ClockId(pid, 0)` + `clock_gettime`.
- **Control loop:** the plant (priority 63, 2 kHz RK4) and the 200 Hz LQR controller talk through **QNX message passing** (`name_attach`, `MsgSend`/`MsgReceive`), not the network stack.
- **Workloads:** `experiment/infer.c` is an unmodified neural-network pool; `experiment/keelprobe.c` is the feasibility probe (R1–R7).
- **Tooling:** `tools/keel-admit`; `tools/target.sh` and `tools/boot-vm.sh` (build, boot, deploy, run, fetch); `tools/summarize.mjs`; a side-by-side replay workstation (`host/ui/compare.html`) that draws every frame from the target's logs; 128 unit checks plus 6 host-tool checks.

Every QNX API, with its file and line, is listed in `docs/QNX_APIS.md`.

**Disclosure:** KEEL was built by the entrant with Claude Code as an AI coding assistant.

## Challenges we ran into

- **Our experiment took down our own tooling.** An uncapped FIFO-40 AI pool starved the orchestration shell, the default sshd, and the disk and network drivers' interrupt threads. We moved orchestration to priority 60 with QNX `on -p`, added a priority-62 management sshd, recorded into `/dev/shmem` (served by the kernel), and added a watchdog. The uncapped baselines still hung the target, and we report that instead of hiding it.
- **Real QNX headers exposed two porting bugs** that our Linux stand-ins had hidden: `RESMGR_OCB_T` is `void`, and sockets need `-lsocket`.
- **Fairness.** The native budget is derived from the CPU count, so at 2 threads native and KEEL give each thread exactly the same budget; they diverge only as the pool grows. keeld runs in every configuration (observing only, outside KEEL), so measurement overhead is identical.
- **Honest numbers.** Repeat runs corrected one of our own claims: KEEL's throughput *matches* native, it does not beat it.

## Accomplishments that we're proud of

- The premise was proved on native QNX before the product was built on it (R1–R7).
- A contract interface that is just a file: `echo` to admit, `cat` to inspect, `ENOSPC` when it doesn't fit.
- Unmodified applications: neither the controller nor the AI is changed or relinked.
- Every claim is tied to a raw file, and failed runs are published alongside successful ones.

## What we learned

- QNX's per-thread budgets are a precise primitive (an external cap took a starved task from 0 % to 62 %). A *workload* is a different unit, and the gap between them is where mixed-criticality systems fail.
- Priority and budgets solve different problems: one orders work, the other bounds it.
- A sporadic budget is a ceiling under contention, not a reservation, so evidence that reserves were met has to come from measurement.

## Limitations

- Measured behaviour on a VM, with 1–3 runs per configuration. This is not a guarantee, and no safety certification is claimed.
- Protection holds only if all work above a reserve is under contract. Interrupt time, kernel time and server work (e.g. `io-sock`) are not billed to clients.
- Admission is a utilisation test with a margin, not a schedulability proof.
- Thread discovery polls `/proc` every 20 ms. Per-thread budgets are floored at 200 µs.
- The cart-pole is simulated. Its controller, scheduling and timing are real QNX.

## What's next for KEEL

- Event-driven thread discovery instead of `/proc` polling.
- Billing server work back to the client through message-passing priority inheritance.
- Running the QNX `ai-camera-app` TensorFlow Lite sample, unmodified, under a contract on a Raspberry Pi 5.
- A schedulability analysis alongside the utilisation check.

**Video:** https://youtu.be/NVNUTch_5-g · **Repository:** https://github.com/ri25-cmd/keel · **Codelab:** https://github.com/ri25-cmd/keel/blob/main/docs/CODELAB.md
