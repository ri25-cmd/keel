# QNX 8.0 APIs used by KEEL, and where

The line numbers are for this commit. Regenerate them with
`grep -n "SchedSet\|ClockId\|DCMD_PROC\|resmgr_\|iofunc_\|dispatch_\|name_attach\|name_open\|Msg" qnx/*.c experiment/keelprobe.c`.

## keeld: the contract daemon (`qnx/keeld.c`)

| Role | QNX API | Location | What it does in KEEL |
|---|---|---|---|
| Interface | `dispatch_create` | `qnx/keeld.c:554` | Creates the dispatch layer for the resource manager |
| | `iofunc_func_init`, `iofunc_attr_init` | `qnx/keeld.c:557`, `:559` | Sets the default POSIX handlers and the attributes of a character device (mode 0666) |
| | `resmgr_attach(…, "/dev/keel", _FTYPE_ANY, …)` | `qnx/keeld.c:561` | Registers `/dev/keel` in the path space, so contracts are plain `echo` and `cat` |
| | `dispatch_context_alloc`, `dispatch_block`, `dispatch_handler` | `qnx/keeld.c:569–572` | The receive loop that serves `/dev/keel` |
| | `iofunc_read_verify`, `_IO_SET_READ_NBYTES`, `SETIOV` | `qnx/keeld.c:495`, `:504`, `:506` | `io_read`: `cat /dev/keel` returns the live contract table |
| | `iofunc_write_verify`, `_IO_WRITE_GET_NBYTES`, `resmgr_msgget` | `qnx/keeld.c:513`, `:516`, `:519` | `io_write`: parses commands. Returning `ENOSPC` makes the client's `write()` fail when admission rejects |
| Discovery | `open("/proc/<pid>/ctl")` + `devctl(DCMD_PROC_TIDSTATUS)` | `qnx/keeld.c:264`, `:269` | Enumerates the threads of an unmodified process, including their current policy and priority, every 20 ms |
| Enforcement | `SchedSet(pid, tid, SCHED_SPORADIC, &sp)` with `sched_ss_init_budget`, `sched_ss_repl_period`, `sched_ss_low_priority`, `sched_ss_max_repl` | `qnx/keeld.c:296–305` | Sets another process's thread to a sporadic budget. The workload budget is divided across the threads it currently has |
| | `SchedSet(…, SCHED_FIFO, …)` | `qnx/keeld.c:325` | Releases enforcement on `mode observe` |
| Measurement | `ClockId(pid, 0)` + `clock_gettime` | `qnx/keeld.c:344` | Per-process CPU clock → each workload's measured share in every 250 ms window |
| | `clock_gettime(CLOCK_PROCESS_CPUTIME_ID)` | `qnx/keeld.c:335` | keeld's own CPU cost (`selfCpu` in telemetry) |
| | `_syspage_ptr->num_cpu` | `qnx/keeld.c:542` | CPU count used by admission and shares |
| Timing | `pthread_setschedparam(SCHED_FIFO, 62)`, `clock_nanosleep(TIMER_ABSTIME)` | `qnx/keeld.c:437`, `:444` | The enforcer runs above every workload it governs, on an absolute 20 ms grid |

## Closed loop: the plant and controller

| QNX API | Location | What it does |
|---|---|---|
| `name_attach(NULL, "keel_plant", 0)` | `qnx/keel_plant.c:254` | The plant registers a name for its channel |
| `MsgReceive`, `MsgReply` | `qnx/keel_plant.c:152`, `:168`, `:178` | Serves SENSE (the reply carries the state) and ACT (applies the force) |
| `_PULSE_CODE_DISCONNECT` → `ConnectDetach`; `_IO_CONNECT` | `qnx/keel_plant.c:155`, `:158` | Housekeeping for `name_open` clients |
| `pthread_setschedparam(SCHED_FIFO, 63)` + `clock_nanosleep` | `qnx/keel_plant.c:96`, `:113` | The physics runs above everything under test, so the world keeps moving |
| `name_open("keel_plant", 0)` | `qnx/keel_ctl.c:123` | The controller connects to the plant |
| `MsgSend` (SENSE, ACT) | `qnx/keel_ctl.c:149`, `:187` | Synchronous send/receive/reply each 5 ms cycle. No network stack in the control path |
| `pthread_setschedparam(SCHED_FIFO, prio)` + `clock_nanosleep(TIMER_ABSTIME)` | `qnx/keel_ctl.c:105`, `:210` | 200 Hz release on an absolute grid |

## Feasibility probe (`experiment/keelprobe.c`)

| QNX API | Location | Used for |
|---|---|---|
| `open("/proc/<pid>/ctl")` + `devctl(DCMD_PROC_TIDSTATUS)` | `experiment/keelprobe.c:277`, `:292` | Thread enumeration (R1, R5, R6) |
| `SchedSet(SCHED_SPORADIC)` / `SchedGet` | `experiment/keelprobe.c:312`, `:317` | External cap, then read back (R1, R2) |
| `SchedSet(SCHED_FIFO)` | `experiment/keelprobe.c:328` | Uncap (A/B runs) |
| `pthread_setschedparam(SCHED_SPORADIC)` on the pool creator | `experiment/keelprobe.c:221–227` | The native-sporadic baseline: do new threads inherit it? (R5) |
| `ClockId` + `clock_gettime`, `_syspage_ptr->num_cpu` | `experiment/keelprobe.c:340`, `:345` | The CPU-share meter |

## Not used, deliberately

- **Adaptive partitioning (APS)**: it is not shipped in QNX 8.0. That gap is the reason KEEL exists.
- **`ThreadCtl`, interrupts, `procmgr_ability`**: not needed. keeld runs as root.
