# QNX 8.0 APIs used by KEEL, and where

Line numbers are for this commit. Regenerate with
`grep -n "SchedSet\|ClockId\|DCMD_PROC\|resmgr_\|iofunc_\|dispatch_\|name_attach\|name_open\|Msg" qnx/*.c experiment/*.c`.

## keeld: the contract daemon (`qnx/keeld.c`)

| Role | QNX API | Location | What it does in KEEL |
|---|---|---|---|
| Interface | `dispatch_create` | `qnx/keeld.c:617` | Dispatch layer for the resource manager |
| | `iofunc_func_init`, `iofunc_attr_init(S_IFCHR \| 0600 or 0660)` | `qnx/keeld.c:620`, `:624` | Default POSIX handlers; a character device, root-only (or one group with `-g`) |
| | `resmgr_attach(…, "/dev/keel", _FTYPE_ANY, …)` | `qnx/keeld.c:627` | Puts `/dev/keel` in the path space, so contracts are plain `echo` and `cat` |
| | `dispatch_context_alloc`, `dispatch_block`, `dispatch_handler` | `qnx/keeld.c:635–638` | The receive loop serving `/dev/keel` |
| | `iofunc_read_verify`, `_IO_SET_READ_NBYTES`, `SETIOV` | `qnx/keeld.c:549`, `:558`, `:560` | `io_read`: `cat /dev/keel` returns the live contract table |
| | `iofunc_write_verify`, `_IO_WRITE_GET_NBYTES`, `resmgr_msgget` | `qnx/keeld.c:567`, `:570`, `:581` | `io_write`: reads the whole write in chunks, one command per line. `ENOSPC` makes the client's `write()` fail when admission refuses |
| Discovery | `open("/proc/<pid>/ctl")` + `devctl(DCMD_PROC_TIDSTATUS)` | `qnx/keeld.c:281`, `:286` | Enumerates an unmodified process's threads, with policy and priority, every 20 ms |
| Enforcement | `SchedSet(pid, tid, SCHED_SPORADIC, &sp)`: `sched_ss_init_budget`, `sched_ss_repl_period`, `sched_ss_low_priority`, `sched_ss_max_repl` | `qnx/keeld.c:335` (budget from `per_thread_budget_ns`, `:310`) | Gives another process's thread its share of the workload budget |
| | `SchedSet(…, SCHED_FIFO, …)` | `qnx/keeld.c:356` | Releases enforcement (observe, detach, drop) |
| Measurement | `ClockId(pid, 0)` + `clock_gettime` | `qnx/keeld.c:376` | Per-process CPU clock → each workload's share per 250 ms window |
| | `clock_gettime(CLOCK_PROCESS_CPUTIME_ID)` | `qnx/keeld.c:367` | keeld's own CPU cost (`selfCpu`) |
| | `_syspage_ptr->num_cpu` | `qnx/keeld.c:605` | CPU count for admission and shares |
| Timing | `pthread_setschedparam(SCHED_FIFO, 62)`, `clock_nanosleep(TIMER_ABSTIME)` | `qnx/keeld.c:473`, `:482` | The enforcer runs above every workload it governs, on an absolute 20 ms grid |

## Closed loop: plant and controller

| QNX API | Location | What it does |
|---|---|---|
| `name_attach(NULL, "keel_plant", 0)` | `qnx/keel_plant.c:258` | The plant registers a named channel |
| `MsgReceive`, `MsgReply` | `qnx/keel_plant.c:152`, `:168`, `:178` | Serves SENSE (reply carries the state) and ACT (applies the force) |
| `_PULSE_CODE_DISCONNECT` → `ConnectDetach`; `_IO_CONNECT` | `qnx/keel_plant.c:155`, `:158` | Housekeeping for `name_open` clients |
| `pthread_setschedparam(SCHED_FIFO, 63)` + `clock_nanosleep` | `qnx/keel_plant.c:96`, `:113` | Physics above everything under test: the world keeps moving |
| `name_open("keel_plant", 0)` | `qnx/keel_ctl.c:129` | The controller connects to the plant |
| `MsgSend` (SENSE, ACT) | `qnx/keel_ctl.c:154`, `:192` | Synchronous send/receive/reply every 5 ms. No network stack in the control path |
| `pthread_setschedparam(SCHED_FIFO, prio)` + `clock_nanosleep(TIMER_ABSTIME)` | `qnx/keel_ctl.c:105`, `:215` | 200 Hz release on an absolute grid |

## Experiment workloads and probe

| QNX API | Location | Used for |
|---|---|---|
| `open("/proc/<pid>/ctl")` + `devctl(DCMD_PROC_TIDSTATUS)` | `experiment/keelprobe.c:292` | Thread enumeration (R1, R5, R6) |
| `SchedSet(SCHED_SPORADIC)` / `SchedGet` | `experiment/keelprobe.c:312`, `:317` | External cap, then read back (R1, R2) |
| `SchedSet(SCHED_FIFO)` | `experiment/keelprobe.c:328` | Uncap (A/B runs) |
| `pthread_setschedparam(SCHED_SPORADIC)` on the pool creator | `experiment/keelprobe.c:221–227` | The native-sporadic baseline: do new threads inherit it? (R5) |
| `ClockId` + `clock_gettime`, `_syspage_ptr->num_cpu` | `experiment/keelprobe.c:340`, `:345` | The CPU-share meter |
| `pthread_setschedparam(SCHED_SPORADIC)`, `pthread_create` with default attributes | `experiment/infer.c:94`, `:103` | The dense-NN inference pool: same baseline, real work |

## Not used, deliberately

- **Adaptive partitioning (APS)**: not shipped in QNX 8.0. That gap is why KEEL exists.
- **`ThreadCtl`, interrupts, `procmgr_ability`**: not needed; keeld runs as root.

## Assumptions not yet verified on QNX 8.0

`/proc/<pid>/ctl` as the device for `DCMD_PROC_TIDSTATUS` (keelprobe falls back to `as`, keeld does not);
`procfs_status.priority` being the base rather than a boosted priority; `SchedSet` on another process's
threads needing only root; `sched_ss_max_repl = 8` within the kernel limit; `ClockId(pid, 0)` returning
the process CPU clock; `resmgr_msgget` reading past `msg_max_size` from the client.
