# KEEL architecture

## Components

```
 QNX 8.0 target (QEMU x86_64, 2 vCPU)                                  development host
 ┌──────────────────────────────────────────────────────────────┐      ┌──────────────────────────┐
 │                                                              │      │ tools/keel-admit         │
 │  shell / init ──write──▶ /dev/keel ◀──cat── operator         │      │  compiles qnx/keeld.c:   │
 │                           │  resmgr (io_read / io_write)     │      │  same parser, admission, │
 │                           ▼                                  │      │  per_thread_budget_ns    │
 │  ┌──────────── keeld  (FIFO 62) ─────────────────┐           │      │                          │
 │  │ contracts ── admission_ok ── ENOSPC on refuse │           │      │ host/plant.mjs           │
 │  │ enforcer thread, absolute 20 ms grid:         │           │ UDP  │  viewer: SSE to the UI,  │
 │  │   /proc/<pid>/ctl + DCMD_PROC_TIDSTATUS ──────┼─ threads  │ ───▶ │  /api/run aligns logs    │
 │  │   per_thread_budget_ns → SchedSet(SPORADIC) ──┼─ budgets  │ 7402 │                          │
 │  │ every 250 ms: ClockId(pid,0) → share, status  │           │ 7403 │ host/ui/index.html  live │
 │  │   → window JSON (UDP + -l log.jsonl)          │           │      │ host/ui/compare.html     │
 │  └───────────────────────────────────────────────┘           │      │   side-by-side replay    │
 │                                                              │      └──────────────────────────┘
 │  keel_plant (FIFO 63, 2 kHz RK4) ◀─MsgSend SENSE/ACT─ keel_ctl (200 Hz LQR, prio 30/50)
 │  keelprobe ctl  (safety monitor, prio 20, 50 Hz)             │
 │  keelprobe pool | infer  (AI pool, prio 40, 2 → 8 threads)   │  ◀── started with keel-run, or attached
 └──────────────────────────────────────────────────────────────┘
```

Nothing under contract links KEEL or knows it exists. keeld acts on other processes only through
procfs, `SchedSet` and per-process CPU clocks. See [QNX_APIS.md](QNX_APIS.md) for each call site.

## Data flow

1. **Admit.** A `contract …` line written to `/dev/keel` is parsed by `cmd_contract`, checked by
   `admission_ok`, and either stored or refused. A refusal returns `ENOSPC` from the client's `write()`;
   the arithmetic stays readable with `cat /dev/keel`.
2. **Attach.** `attach <group> <pid>` (or `keel-run`, which attaches its own pid and `exec`s) adds a
   process. All its threads, present and future, belong to the group.
3. **Enforce, every 20 ms** (enforcer thread at FIFO 62, `clock_nanosleep(TIMER_ABSTIME)`; after a
   stall it resumes on the grid rather than bursting):
   - `refresh_threads`: walk `/proc/<pid>/ctl` with `DCMD_PROC_TIDSTATUS` from tid 1 upwards; dead
     threads are dropped, known threads keep their applied budget.
   - `enforce_group`: `per = per_thread_budget_ns(g, nth)` = `limit × CPUs × period / nth`, capped at
     95% of the period and floored at 200 µs. Only threads whose budget changed, or whose policy
     drifted away from `SCHED_SPORADIC`, get a `SchedSet` (re-setting restarts replenishment). Every
     apply is logged with its `CLOCK_MONOTONIC` time.
4. **Measure, every 250 ms.** `ClockId(pid, 0)` per process, summed per group, divided by window ×
   CPUs, gives each workload's share. A reserve that received less than it needs is `starved`, and the
   limit group above it that exceeded its share is named as the cause (`violated`). The window is
   emitted as one JSON line (UDP telemetry and the `-l` log), including keeld's own CPU (`selfCpu`).
5. **Observe mode** runs steps 3a and 4 but applies nothing, and releases budgets on entry. All four
   experimental conditions run keeld, so measurement cost is identical.

## Admission rule

For every reserve R:

    Σ cpu(g) over contracts g with prio(g) ≥ prio(R), including R   ≤   u × CPUs      (u = 0.90)

with `cpu(limit) = limit × CPUs` and `cpu(reserve) = C / T`. Work outside any contract is assumed
absent above R; the measurement step reports where that assumption is broken. This is a necessary
condition with a margin, not a response-time analysis.

## Time alignment of the logs

Every log on the target is stamped with `CLOCK_MONOTONIC`, so the replay puts them on one axis:

| Source | Field | Becomes |
|---|---|---|
| `keel_plant` summary `<run>.json` | `t0Ns`: monotonic time at plant t = 0 | the origin |
| `keel_plant` trace `<run>.csv` | `t` (plant time, 100 Hz) | used as is |
| keeld windows `<run>.keeld.jsonl` | `mono` | `(mono − t0Ns) / 1e9` |
| keeld apply events | `tMonoNs` | same; enforcement delay = apply − create |
| pool `<run>.pool.txt` | `create,<mono>,…` and `work,<mono>,…` | same |
| monitor `<run>.monitor.csv` | `t_s` since the monitor's own start (≈ 0.1 s after t0) | used as is, documented offset |

`host/plant.mjs` `/api/run?id=<run>` performs the alignment and `host/ui/compare.html` replays two runs
in lockstep. Configuration logged per run (`<run>.config.txt`) is shown alongside, so the per-thread
budget the native baseline was given is what the kernel was actually told.

## Why these choices

- **A resource manager, not a library.** Contracts are files: `echo`, `cat`, shell scripts and
  permissions work unchanged, and no workload links anything.
- **SCHED_SPORADIC as the actuator.** It is QNX's own budget mechanism and the kernel enforces it
  between keeld's passes; keeld only re-divides the budget when the thread count changes.
- **Same code on host and target.** `keel-admit` and the unit tests compile `qnx/keeld.c` against
  stand-in headers, so the arithmetic a developer checks offline is the arithmetic keeld runs.
