# KEEL

**Intelligence without interference.** Workload-level CPU contracts for Physical AI on QNX 8.0.

A robot runs a balance controller, a safety monitor and an AI perception workload on one chip.
QNX 8.0 does not ship adaptive partitioning. Its sporadic scheduler budgets **threads**, but an
inference runtime is a **thread pool that grows**. Every new thread arrives with a full budget of
its own, so a budget that is correct for 2 threads is 4× the intended CPU at 8. Priority does not
rescue you either: it can protect the one task at the top, but the safety monitor below the AI
still starves. **KEEL** is a small QNX daemon that turns the per-thread mechanism into a
per-workload contract: it **admits** contracts only if every reserve still fits, **enforces** one
budget across however many threads a workload has, and **measures** what each workload actually
received. Programs under contract are not modified, recompiled or relinked.

> **Status (15 Dec 2026).** Built with QNX SDP 8.0 (`qcc`, gcc 12.2 for x86_64) and run on **QNX 8.0.0 x86_64,
> 2 vCPUs, QEMU/KVM**. Every number below comes from files the target wrote, in [results/raw](results/raw), summarised
> by `tools/summarize.mjs` into [results/SUMMARY.md](results/SUMMARY.md). Runs that failed are listed there too.
> This is a hackathon-scale evidence set: 1 to 2 runs per condition, on a VM rather than hardware.

**Headline result (QNX 8.0, 2 CPUs, the same neural-network pool growing from 2 to 8 threads):**
giving the controller top priority *alone* hung the target in both attempts (2 of 2): the AI pool starved the
network and disk drivers. **Priority plus one KEEL contract** kept the pole up in **3 of 3 runs**. The controller missed 4–7 of about
8,000 deadlines (under 0.1 %), the safety monitor missed 0.8–1.1 %, and the AI still delivered 8,530–8,938 frames/s,
about the same as the 8,602 it got under native sporadic budgets, which let the pole fall at 9.7 s. keeld used
0.10 % of the CPU.

Video (2:52, narrated): **[YouTube](https://youtu.be/NVNUTch_5-g)** · file: [results/video/keel.mp4](results/video/keel.mp4) · Screenshot: [docs/screenshots/compare-qnx.png](docs/screenshots/compare-qnx.png)

![KEEL replay of the QNX runs](docs/screenshots/compare-qnx.png)

Architecture: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) · QNX APIs by file and line:
[docs/QNX_APIS.md](docs/QNX_APIS.md) · Codelab: [docs/CODELAB.md](docs/CODELAB.md)

## For judges: the 60-second tour

| Look at | What it shows |
|---|---|
| [results/SUMMARY.md](results/SUMMARY.md) | Every QNX 8.0 run, failures included, generated from [results/raw](results/raw) by `tools/summarize.mjs` |
| [results/raw/probe-20261215T155126.txt](results/raw/probe-20261215T155126.txt) | R5, the premise: a native sporadic pool sized for 2 threads drives another task to 0.0 % from its 4th thread |
| [results/video/keel.mp4](results/video/keel.mp4) | 2:52 narrated video; the replay is drawn frame by frame from the target's logs |
| [qnx/keeld.c](qnx/keeld.c) | The daemon: `resmgr_attach` (/dev/keel), `DCMD_PROC_TIDSTATUS`, `SchedSet(SCHED_SPORADIC)`, `ClockId`. Map: [docs/QNX_APIS.md](docs/QNX_APIS.md) |
| [results/admit/overcommit.txt](results/admit/overcommit.txt) | `keel-admit` refusing a contract set that does not fit, with the arithmetic |
| [results/build.log](results/build.log) | The `qcc` build for QNX 8.0 x86_64 |
| [docs/CODELAB.md](docs/CODELAB.md) | 30-minute tutorial with real target output |

## What is in the box

| Component | Where | What it is |
|---|---|---|
| `keeld` | `qnx/keeld.c` | The contract daemon. A resource manager at `/dev/keel`; 20 ms enforcement, 250 ms measurement. |
| `keel-run` | `qnx/keel-run` | Starts an **unmodified** program under a contract: attaches its own pid, then `exec`s the program. |
| `keel-admit` | `tools/keel-admit` | Host tool. Checks a contract file offline using **keeld's own** parser, admission test and budget split (it compiles `qnx/keeld.c`). Exit 1 on rejection, so it works in CI. |
| Workstation | `host/ui/index.html`, `host/ui/compare.html` | Live view of a run, and a side-by-side replay of two recorded runs on one timeline. |
| Experiment | `qnx/run-condition.sh`, `qnx/probe.sh`, `experiment/` | The four-way comparison, the native feasibility probe, and two workloads that know nothing about KEEL. |

## 60-second quickstart (no QNX needed)

`keel-admit` runs on any Linux or WSL host with a C compiler:

```sh
tools/keel-admit -c 2 examples/robot.conf        # admitted; prints the budget table below
tools/keel-admit -c 4 examples/overcommit.conf   # REJECTED, with keeld's arithmetic; exit 1
sh tools/test-admit.sh && sh tests/run.sh        # golden checks + 123 unit checks
```

For the 60% perception contract on 2 CPUs (`examples/robot.conf`), it prints how the workload's
CPU ceiling evolves as its pool grows. This is configuration arithmetic, not a measurement:

```
  threads    native/thread   native CPU      keel/thread     keel CPU
        2          6.00 ms      1.20               6.00 ms      1.20
        3          6.00 ms      1.80 OVER          4.00 ms      1.20
        8          6.00 ms      2.00 OVER          1.50 ms      1.20
```

At 2 threads, native and KEEL are identical. They diverge only because the pool grows.

## Build and run on QNX

| | |
|---|---|
| OS | QNX 8.0 (SDP 8.0, QNX Everywhere non-commercial licence) |
| Target | x86_64 under QEMU/KVM, built with `mkqnximage`; **2 vCPUs** for the experiment |
| Toolchain | `qcc -Vgcc_ntox86_64` (GCC from SDP 8.0) |
| Host | Ubuntu 24.04 on WSL2; Node.js 22 for the workstation |

```sh
source ~/qnx800/qnxsdp-env.sh
tools/target.sh image          # build and boot the QEMU target in ~/keel-vm
tools/target.sh build          # qcc: keeld keel_ctl keel_plant keelprobe infer -> results/build.log
tools/target.sh deploy         # binaries and scripts to /tmp/keel on the target
tools/target.sh probe          # Part A: native feasibility (R1 R3 R5 R6 R7), raw output fetched
tools/target.sh matrix 5 40    # Part B: 4 conditions x seeds 1..5, interleaved, then fetched
node host/plant.mjs --remote   # workstation: http://localhost:8080 (live), /compare.html (replay)
```

## Manage your own application

```sh
keeld &                                                      # as root; /dev/keel is 0600 (-g gid for 0660)
cat examples/robot.conf > /dev/keel                           # admit contracts; comments are ignored (a refusal fails the write: ENOSPC)
keel-run perception /opt/ai/detector --model net.tflite      # new program, under contract from its first instruction
echo "attach perception 4110" > /dev/keel                    # or a process that is already running
echo "mode keel" > /dev/keel                                 # enforce ("mode observe" measures only)
cat /dev/keel                                                # live table: threads, budgets, measured share, status
```

Every thread the program creates later is found within one 20 ms enforcement period and given its
share of the workload budget. Nothing is preloaded, wrapped or linked into the program.

## Contract language

One command per line, written to `/dev/keel` (or checked with `keel-admit`):

| Command | Meaning |
|---|---|
| `contract name=N role=R prio=P limit=X% [period=10ms] [low=5]` | A **limit**: the whole workload may use at most X% of the machine. keeld divides the budget across its threads as `SCHED_SPORADIC` budgets at `prio`, dropping to `low` when exhausted. |
| `contract name=N role=R prio=P reserve=C/T` | A **reserve**: the workload needs C of CPU every T. Admission protects it. |
| `attach N <pid>` / `detach N <pid>` | Add or remove a process. All its threads, present and future, belong to N. |
| `mode keel` / `mode observe` | Enforce, or measure without enforcing (budgets are released). |
| `drop N` | Remove a contract and release its threads. |

**Admission rule.** For every reserve R: the CPU contracted at or above R's priority, including R
itself, must fit in `u × CPUs` (default u = 0.90). A limit counts as `limit × CPUs`, a reserve as C/T.
A replacement contract is tested in place of the one it replaces. This is a necessary condition plus a
margin, **not** a schedulability proof.

## The experiment

Identical binaries, seed, initial tilt and workloads. Only the scheduling arrangement differs:

| Condition | Arrangement | What it tests |
|---|---|---|
| `control-first` | controller 50, AI pool 40 (FIFO), monitor 20 | The textbook fix. Expected: the pole holds, the monitor below the AI starves. |
| `priority` | AI 40 above controller 30 (FIFO, no budget) | Reference point: the AI runtime's priority is not ours to choose. |
| `native-sporadic` | as `priority`, creator `SCHED_SPORADIC`, budget min(60×NCPU×10000/200, 9500) µs per thread | Correctly configured native QNX for the pool's first 2 threads. |
| `keel` | as `priority`, one 60% contract enforced by keeld | The contribution. |

The workloads: the plant (prio 63, 2 kHz RK4, on the target), the 200 Hz LQR controller (1 ms CPU per
cycle, `MsgSend` to the plant), a 50 Hz safety monitor (2 ms per cycle, prio 20), and an AI pool at prio 40
that grows from 2 to 8 threads, one every 3 s (`keelprobe pool`, or `WORKLOAD=infer` for a real dense-NN
pool). keeld runs in **every** condition (observe mode outside `keel`), so measurement and its overhead are
identical. Each run writes `<run>.config.txt` (uname, NCPU, budgets, priorities, seed). Full protocol:
[experiment/EXPERIMENT.md](experiment/EXPERIMENT.md).

## Results

Same binaries, same seed, the same unmodified neural-network pool (`experiment/infer.c`: 3 dense layers,
256 wide, batch 16). The pool starts with 2 threads at t = 3 s and adds one every 3 s up to 8. The controller
runs at prio 30, below the AI at 40. The safety monitor runs at prio 20. Native sporadic gets the budget that
is exactly right for 2 threads, 6 ms / 10 ms per thread. KEEL gets one contract of 60 % of the machine.

| condition (QNX 8.0, 2 CPUs) | pole | longest controller gap | safety monitor deadlines missed | AI CPU (mean) | NN frames / s at 8 threads | run |
|---|---|---|---|---|---|---|
| **native-sporadic** | **fell at 9.7 s** | **31.0 s** (the controller got no CPU) | **91.9 %** | 82 % | 8,602 | [native-sporadic-20261215T162009-s1](results/raw) |
| **keel** | held, max tilt 2.1° | 54 ms | **1.7 %** | 81 % | 6,653 | [keel-20261215T155452-s1](results/raw) |
| **keel + controller at prio 50** (3 runs) | **held 3 / 3**, max tilt ≤ 2.1° | **9–13 ms** (4–7 of ~8,000 deadlines missed) | **0.8–1.1 %** | 81 % | **8,530–8,938** | [keel-20261215T172202-s1](results/raw) |
| **keel** (repeat) | held, max tilt 2.1° | (not recorded) | **3.2 %** | 80 % | 5,911 | [keel-20261215T160623-s1](results/raw) |
| control-first, priority | did not complete | | | | | see below |

- **Priority and KEEL are complementary.** Priority decides *who goes first*. The contract decides *how much
  the AI may take*, however many threads it has. With the controller above the AI, the contract is what keeps the
  monitor, the network stack and the disk alive. Without the contract (`control-first`), the target hung in both attempts. keeld was running in observe mode, and its blocked telemetry may have contributed.
- **The workload bound holds as the pool grows.** Under KEEL the AI's CPU stayed between 77 % and 83 % from 3 to
  9 threads. keeld re-divided the budget from 4.0 ms to 1.33 ms per thread. Under native sporadic, every new thread
  brought its own 6 ms (R5 below).
- **"60 %" is the AI's time above the controller and the monitor, not its total.** When its budget is spent,
  an AI thread runs on at priority 5 and soaks up CPU nobody else wants (R3). The AI's 80 % is that 60 % plus
  otherwise idle time, which is why the monitor still meets its deadlines.
- **The price of KEEL is throughput and controller jitter.** NN throughput was 6,653 frames/s against 8,602 under
  native sporadic. The controller, running *below* the AI, missed 31 % of its 5 ms deadlines (1,820 of 5,902
  cycles), because a 10 ms contract period lets the AI run for several milliseconds at a stretch. Its rate fell from 200 to about
  120 commands/s as the pool grew, and the pole held. Under native sporadic it delivered none for 31 s.
- **A 2 ms contract period made things worse:** the pole fell at 21.5 s and the monitor missed 70 %
  ([keel-20261215T160827-s1](results/raw)). Per-thread budgets of about 270 µs are below what sporadic accounting
  enforces well on this VM.
- **The uncapped baselines took the target down.** With 8 FIFO-40 threads on both CPUs, the target stopped
  answering, even on a priority-62 management sshd: QNX's network and disk drivers' interrupt threads run below 40.
  `control-first` hung the target in 2 of 2 attempts and produced no data. `priority` was never reached: earlier runs in the same sequence hung first.
- **keeld's cost:** 0.17–0.21 % of the machine. **Enforcement delay**, from a new thread's `create` to keeld's
  `SchedSet` on it: median 5.9–12.8 ms, maximum 17.5–19.7 ms, within the 20 ms discovery period.

Feasibility probe (Part A), measured on QNX 8.0.0 x86_64, 2 vCPUs (QEMU/KVM), raw output
[results/raw/probe-20261215T155126.txt](results/raw/probe-20261215T155126.txt). Shares are % of both CPUs, 1 s samples.

| test | question | result on QNX 8.0 |
|---|---|---|
| R1 | Can one process put another's threads on SCHED_SPORADIC with SchedSet? | **Yes.** Victim (FIFO 10) under an uncapped rogue (FIFO 40, 2 threads): **0.0 %**. After an external 3 ms / 10 ms cap: victim **61–63 %**, rogue **36 %** (budget predicts 30 %: ~6 points overshoot on this VM). |
| R7 | Is re-applying the same budget at 100 Hz harmless? | **Yes.** Victim 62–63 %, unchanged. |
| R3 | Is a budget a ceiling or a reservation? | **A ceiling under contention only.** Capped rogue alone: **98.9 %** (exhausted threads run on at the low priority). |
| R5 | Does a correctly sized native sporadic pool stay bounded as it grows 2 → 8? | **No.** Creator SPORADIC 6 ms / 10 ms (right for 2 threads on 2 CPUs). Victim 35–50 % at 2–3 threads, **0.0 % from the 4th thread on**: every new thread brings its own 6 ms. With 4 threads the starved filesystem also blocked a prio-63 writer for **87 s**. |
| R6 | Do threads created after an external cap inherit it? | **They inherit the policy** (`create,…,policy=SPORADIC` in the log), so the per-thread cap follows them, and the aggregate still escapes: victim **0.0 %** from 4 threads. |

This is the gap KEEL closes: QNX enforces budgets per thread, exactly and externally (R1, R7); nothing bounds a workload whose thread count changes (R5, R6).

## Limitations (stated, not hidden)

- **Measured behaviour, not a guarantee and not a certification.** Protection holds only if all work above
  a reserve is under contract. Interrupt and kernel time are not accounted for. KEEL makes no functional
  safety claim.
- **Admission is a utilisation test with a margin**, not a schedulability proof for fixed-priority SMP.
- **Thread discovery uses `/proc`**, which QNX documents as a debugging interface. A new thread runs on
  its inherited attributes for up to one 20 ms period before it is rebalanced.
- **Per-thread budgets are floored at 200 µs**, so very large pools exceed their contract; telemetry shows it.
- **Work done on a client's behalf by servers** (e.g. `io-sock`) is not billed to the client.
- **QEMU timing.** The host can take CPU from the guest at any moment; results are from a VM, not hardware.
- `release` restores threads to `SCHED_FIFO` at the contract priority, not their original policy.
  At most 64 threads per group are governed; more are ignored.
- **Verified on QNX 8.0:**
  - `DCMD_PROC_TIDSTATUS` on `/proc/<pid>/ctl` discovers every thread.
  - Root can apply `SchedSet` to another process's threads (R1).
  - `sched_ss_max_repl = 8` is accepted.
  - `ClockId(pid, 0)` measures process CPU.
  - `procfs_status.priority` is the *current* priority: a thread that has spent its budget reads as 5.
- **Not verified:** `resmgr_msgget` beyond `msg_max_size`, because the scripts write one line at a time.
- **keeld's telemetry `sendto` can block when the network stack is starved.** In the uncapped baselines this
  stalled `/dev/keel`. A real deployment should keep telemetry outside the lock.
- **The plant is simulated.** The controller, its scheduling and its timing are real QNX behaviour; the
  cart and pole are not.

## Related work

QNX 7.x offered adaptive partitioning; QNX 8.0 does not. Another entry in this hackathon, *Balance Bot*,
lists "adaptive partitioning: give the AI a guaranteed CPU budget" as its next step. KEEL is an attempt at
exactly that layer, built only from QNX 8.0 primitives that any process with root can use today.

## Licence and credits

Apache-2.0 ([LICENSE](LICENSE)). Built by the entrant during the QNX Global Hackathon 2026 with
Claude Code (Anthropic) as an engineering assistant. No third-party code is vendored.
