# KEEL

**Intelligence without interference.** Workload-level CPU contracts for Physical AI on QNX 8.0.

A robot runs a balance controller and an AI perception workload on one chip. QNX 8.0 no longer
ships adaptive partitioning (APS). Its sporadic scheduler budgets **threads**, but an AI runtime
is a **thread pool that grows**. Each new thread brings a full budget of its own, so a correctly
configured budget for 2 threads becomes 4× that budget at 8 threads, and the controller starves.

KEEL turns QNX's per-thread mechanism into a per-workload contract:

| | What KEEL does | QNX primitive |
|---|---|---|
| **Admit** | Accepts a contract only if every reserve below it still fits under an explicit utilisation bound. Otherwise `write()` to `/dev/keel` fails with `ENOSPC` and the arithmetic is kept. | resource manager (`resmgr_attach`, `iofunc_*`) |
| **Enforce** | Every 20 ms, finds the workload's threads and splits its budget across them as per-thread `SCHED_SPORADIC` budgets. New threads are absorbed and the total stays constant. | `/proc/<pid>/ctl` + `DCMD_PROC_TIDSTATUS`, `SchedSet()` |
| **Observe** | Every 250 ms, measures each workload's CPU share from per-process CPU clocks. A starved reserve names the workload that took its CPU. | `ClockId()`, `clock_gettime()` |

Neither the controller nor the AI process is modified or relinked.

## Status — read this first

| Component | State |
|---|---|
| Physics plant (`host/plant.mjs`) and closed loop with `keel_ctl` | **Tested on Linux.** The pole holds within ±1.6° for 20 s at 200 commands/s; `SIGSTOP` on the controller drops it in < 1.2 s; stalls ≤ 250 ms are recovered and ≥ 350 ms are not. |
| Workstation UI (`host/ui`) | **Tested on live plant data** at 1920×1080. Workload panels rendered only with a labelled synthetic test feed so far. |
| `keeld` admission, contract parser, budget division, drift re-assertion | **Unit-tested on Linux** with stand-in QNX headers (logic only). |
| `keeld`, `keelprobe` on QNX 8.0 | **Not yet run.** Compile-checked against stand-in headers only. |
| Every scheduling claim above | **Unproven until experiments R1–R9 run on QNX.** See `experiment/EXPERIMENT.md`. |

## Layout

```
qnx/keeld.c            the contract daemon and /dev/keel resource manager
qnx/keel_ctl.c         200 Hz LQR balance controller (runs on QNX, talks UDP to the plant)
qnx/run-condition.sh   runs one experimental condition on the target
experiment/keelprobe.c feasibility probe: hogs, growing pools, cap/uncap, CPU-share meter
host/plant.mjs         real-time cart-pole physics, UDP bridge, recorder, UI server
host/ui/index.html     the engineering workstation
tools/lqr.py           derives the controller gains (no dependencies)
tools/target.sh        build, boot and deploy the QEMU target
results/               recorded runs (JSON), written by the plant
```

## Run it

In WSL/Ubuntu, with QNX SDP 8.0 installed in `~/qnx800`:

```sh
tools/target.sh image && tools/target.sh build && tools/target.sh deploy
node host/plant.mjs --ctl "$(cd ~/keel-vm && mkqnximage --getip):7401"
# open http://localhost:8080, then on the target:
/tmp/keel/run-condition.sh keel "$(tools/target.sh hostip)" 40
```

## Fair comparison

The same binaries, seed and workload run under four arrangements:

1. **control-first**: controller above the AI. This is the textbook fix, and it works when you
   own every priority.
2. **priority**: the AI runs above the controller.
3. **native-sporadic**: as 2, with the AI's budget correctly sized for its starting pool.
4. **keel**: as 2, under a 60% workload contract.

## Limitations (stated, not hidden)

- **Guarantees are derived, not absolute.** The controller's protection comes from limiting
  everything above it. It holds only if all work above the controller is under contract.
  Interrupt and kernel time are not accounted for. Under QEMU, the host can take CPU away from
  the guest at any time.
- **Admission is a utilisation test with a margin**, not a schedulability proof for
  fixed-priority scheduling on SMP.
- **Thread discovery uses `/proc`**, which QNX documents as a debugging interface not intended
  for production control. A new thread can run on its inherited budget for up to one
  discovery period (20 ms) before it is rebalanced.
- **Per-thread budgets are floored at 200 µs.** Very large pools therefore exceed the
  contract, and telemetry shows this.
- **Work done on a client's behalf is not billed to that client.** This includes servers such
  as `io-sock`, which carries the controller's own UDP traffic.
- **The plant is simulated.** The controller, its scheduling and its timing are real QNX
  behaviour; the cart and pole are not.
