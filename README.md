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

> **Status (15 Dec 2026).** All code is written and unit-tested on Linux against stand-in QNX headers
> (123 checks). **No QNX run has happened yet**: QNX SDP 8.0 was still being installed. Every number in
> *Results* is a `[[R:…]]` placeholder until it is measured on the target, and the QNX API assumptions
> listed under *Limitations* are unverified until then.

Architecture: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) · QNX APIs by file and line:
[docs/QNX_APIS.md](docs/QNX_APIS.md) · Codelab: [docs/CODELAB.md](docs/CODELAB.md)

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

Not yet measured. Every value below is filled from `results/raw/` after the runs, and only then.

| Condition | Balance held (runs) | Monitor misses | Max controller gap | AI CPU share | AI useful work |
|---|---|---|---|---|---|
| control-first | [[R:cf.held]] | [[R:cf.mon]] | [[R:cf.gap]] | [[R:cf.ai]] | [[R:cf.work]] |
| priority | [[R:pr.held]] | [[R:pr.mon]] | [[R:pr.gap]] | [[R:pr.ai]] | [[R:pr.work]] |
| native-sporadic | [[R:ns.held]] | [[R:ns.mon]] | [[R:ns.gap]] | [[R:ns.ai]] | [[R:ns.work]] |
| keel | [[R:k.held]] | [[R:k.mon]] | [[R:k.gap]] | [[R:k.ai]] | [[R:k.work]] |

Feasibility probe (Part A): R1 [[R:R1]], R3 [[R:R3]], R5 [[R:R5]], R6 [[R:R6]], R7 [[R:R7]].
keeld's own CPU: [[R:selfCpu]]. Enforcement delay (thread `create` to `apply`): [[R:delay]].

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
- **Unverified until the first QNX run:** `/proc/<pid>/ctl` as the device for `DCMD_PROC_TIDSTATUS`;
  whether `procfs_status.priority` is the base or a boosted priority; `SchedSet` on another process's threads
  needing only root; `sched_ss_max_repl = 8` within the kernel limit; `ClockId(pid, 0)` giving the process
  CPU clock; `resmgr_msgget` reading beyond `msg_max_size`.
- **The plant is simulated.** The controller, its scheduling and its timing are real QNX behaviour; the
  cart and pole are not.

## Related work

QNX 7.x offered adaptive partitioning; QNX 8.0 does not. Another entry in this hackathon, *Balance Bot*,
lists "adaptive partitioning: give the AI a guaranteed CPU budget" as its next step. KEEL is an attempt at
exactly that layer, built only from QNX 8.0 primitives that any process with root can use today.

## Licence and credits

Apache-2.0 ([LICENSE](LICENSE)). Built by the entrant during the QNX Global Hackathon 2026 with
Claude Code (Anthropic) as an engineering assistant. No third-party code is vendored.
