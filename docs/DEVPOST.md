# KEEL — Intelligence without interference

**Category:** Robotics & Medical
**Tagline:** Workload-level CPU contracts for Physical AI on QNX 8.0.

> Every number in "Measured results" is a placeholder `[[R:...]]` that names the raw file it will come from.
> None may be filled in except from a real QNX 8.0 run committed in `results/raw/`.

## Inspiration

QNX ships the samples that put AI on a robot: `ai-camera-app` (TensorFlow Lite on the QNX Sensor
Framework), `pytorch_classifier_example` and `hailo-object-detection`. The next question every
robotics team asks is what happens to the balance loop when that inference runs on the same chip.

AI runtimes are thread pools that grow, while QNX 8.0's controls work per thread:
- QNX 8.0 does not include adaptive partitioning.
- `SCHED_SPORADIC` budgets **threads**, not workloads.
- A budget sized correctly for a 2-thread pool becomes 4× that budget once the pool has grown to
  8 threads, and the control loop underneath starves.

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
  - `host/plant.mjs` and `host/ui` form the engineering workstation.
  - `tests/` holds Linux unit tests of keeld's logic against stand-in QNX headers.
- Built with `qcc -Vgcc_ntox86_64` from QNX SDP 8.0 and run on QEMU x86_64 created by `mkqnximage`.

Every API, with its file and line: [docs/QNX_APIS.md](QNX_APIS.md).

**Disclosure:** KEEL was built by the entrant with Claude Code as an AI coding assistant.

## Measured results

QNX 8.0, QEMU x86_64, `[[R:results/raw/env.txt — vCPUs, QEMU cmdline]]` vCPUs. Five seeds per
condition.

| Condition | Balance held | Max \|θ\| | Controller deadline misses | Monitor misses | AI throughput (units/s) | AI CPU share |
|---|---|---|---|---|---|---|
| control-first | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.monitor.csv]]` | `[[R:*.pool.txt]]` | `[[R:*.keeld.jsonl]]` |
| priority | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.monitor.csv]]` | `[[R:*.pool.txt]]` | `[[R:*.keeld.jsonl]]` |
| native-sporadic | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.monitor.csv]]` | `[[R:*.pool.txt]]` | `[[R:*.keeld.jsonl]]` |
| keel | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.json]]` | `[[R:*.monitor.csv]]` | `[[R:*.pool.txt]]` | `[[R:*.keeld.jsonl]]` |

- **Premise test (R5):** the victim's CPU share under native sporadic scheduling as the pool grows
  from 2 to 8 threads: `[[R:results/raw/r5.txt]]`.
- **Enforcement delay** from a new thread's creation to its budget being applied:
  `[[R:*.keeld.jsonl apply vs *.pool.txt create]]`.
- **keeld's own CPU cost:** `[[R:*.keeld.jsonl selfCpu]]`.

## Challenges we ran into

- Proving the premise before building on it. The `keelprobe` experiments (R1–R8) check whether
  sporadic budgets can be set on another process, whether new threads inherit them, and whether
  native sporadic scheduling already holds a group budget. The decision rules were written before
  any run.
- Making the comparison fair: identical binaries, seed and initial tilt, and a native-sporadic
  baseline configured correctly for its starting pool rather than set up to fail.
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

## What's next

- Replace `/proc` polling with a QNX event-driven hook for thread creation.
- Bill server work back to the client through message-passing priority inheritance.
- Run the `ai-camera-app` TensorFlow Lite sample, unmodified, as the governed workload on a
  Raspberry Pi 5.
- Add a schedulability analysis alongside the utilisation check.

## Links

- Repository: `[[repo URL]]`
- Video: `[[YouTube URL]]`
- Codelab: [docs/CODELAB.md](CODELAB.md)
