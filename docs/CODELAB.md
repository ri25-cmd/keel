# Codelab: give an unmodified thread pool a CPU budget on QNX 8.0

**Time:** 30 minutes. **You need:** QNX SDP 8.0, a QNX 8.0 x86_64 QEMU target (`mkqnximage`), and root on the target.

> **Status of the sample output.** Every block marked `PLACEHOLDER` below is the format the tools print.
> It is **not** a measured result. The placeholders are replaced with real target output in
> `results/raw/` once the runs are done. Do not quote numbers from a placeholder.

## What you will learn

- Why a correct `SCHED_SPORADIC` budget stops being correct when a process adds threads.
- How to find and re-schedule another process's threads with `/proc/<pid>/ctl`, `DCMD_PROC_TIDSTATUS` and `SchedSet()`.
- How to measure a process's CPU share with `ClockId()`.
- How to write a workload contract to `/dev/keel` and watch admission control reject one that does not fit.

## 1. Build and deploy

On the host (WSL/Ubuntu or Linux):

```sh
source ~/qnx800/qnxsdp-env.sh
tools/target.sh image      # boots a headless QEMU target in ~/keel-vm
tools/target.sh build      # qcc -Vgcc_ntox86_64: keeld, keel_ctl, keel_plant, keelprobe
tools/target.sh deploy     # copies everything to /tmp/keel on the target
tools/target.sh ssh
```

## 2. See the problem: a per-thread budget does not hold a growing pool

On the target, start a "victim" that shows the CPU left over for lower-priority work. Then start a pool whose
creator is `SCHED_SPORADIC`, sized for 2 threads, that grows by one thread every 3 s:

```sh
cd /tmp/keel
./keelprobe hog 2 10 &  VICTIM=$!          # 2 spinning threads at prio 10
./keelprobe share $VICTIM 30 > victim.csv &
./keelprobe pool 2 8 3000 40 3000 10000    # prio 40, 3 ms / 10 ms each, +1 thread per 3 s
```

The pool prints a `create,` line for each thread, with the policy that thread actually received:

```text
PLACEHOLDER: create,<mono_ns>,3,policy=<FIFO|SPORADIC>,prio=40
```

Plot `victim.csv` against the `create` times. If new threads inherit the sporadic budget, every thread adds
another 30% of a CPU at priority 40. The pool's total therefore grows with its size, and the victim's share
falls. This is experiment R5 in `experiment/EXPERIMENT.md`.

```text
PLACEHOLDER: t_s,cpu_share_pct_of_<n>_cpus
```

## 3. Budget another process from outside

`keelprobe cap` does the core move in about 40 lines: open `/proc/<pid>/ctl`, walk the threads with
`devctl(DCMD_PROC_TIDSTATUS)`, then call `SchedSet(pid, tid, SCHED_SPORADIC, &sp)` on each. After that, it **exits**.
Whatever holds afterwards is held by the kernel, not by the tool.

```sh
./keelprobe hog 4 40 &  AI=$!
./keelprobe cap $AI 3000 10000 40 5        # 3 ms / 10 ms per thread, idle CPU at prio 5
```

```text
PLACEHOLDER:   tid <n> -> policy <p> (SPORADIC=<p>) prio 40 low 5
PLACEHOLDER: capped <n> threads; keelprobe now exits - enforcement is the kernel's
```

Read the code in `experiment/keelprobe.c` (`for_each_thread`, `cap_one`).

## 4. Make it a contract: keeld and /dev/keel

`keeld` repeats step 3 every 20 ms for each workload under contract. It divides one **workload** budget across
however many threads the workload has at that moment. Start it and declare three workloads:

```sh
./keeld -t <host-ip>:7402 &
echo "contract name=control role=control prio=30 reserve=1ms/5ms"  > /dev/keel
echo "contract name=monitor role=safety prio=20 reserve=2ms/20ms"  > /dev/keel
echo "contract name=perception role=ai prio=40 low=5 limit=60% period=10ms" > /dev/keel
echo "mode keel" > /dev/keel
./keelprobe pool 2 8 3000 40 &  echo "attach perception $!" > /dev/keel
cat /dev/keel
```

```text
PLACEHOLDER: keeld  mode=keel  cpus=<n>  bound=0.90
PLACEHOLDER: perception   ai       prio 40  threads  <n>  cpu  <x>%  ok
PLACEHOLDER:     pid <p> tid <t> SPORADIC 40 budget <us> us
```

As the pool grows from 2 to 8 threads, each thread's budget shrinks and the total stays constant. With 1 CPU and a
60% limit, the total is 6 ms per 10 ms: 3 ms each at 2 threads and 750 µs each at 8. This division is tested on
Linux by `tests/run.sh`. Whether the kernel holds it is what step 2's measurement checks.

## 5. Admission control

Ask for more than fits:

```sh
echo "contract name=perception role=ai prio=40 low=5 limit=80% period=10ms" > /dev/keel
# sh: write error: No space left on device   (ENOSPC)
cat /dev/keel | tail -1
```

```text
REJECTED perception: reserve 'control' at prio 30: control 0.20 + perception 0.80 = 1.00 CPU > 0.90 x 1 CPU
```

This rejection line is produced by keeld's admission logic. The unit tests reproduce it exactly on Linux. On a
target it prints the CPU count of that target. The old 60% contract stays in force.

## 6. What this does not give you

Admission is a utilisation test with a margin, not a schedulability proof. `/proc` is a debugging interface. A new
thread runs on its inherited parameters for up to 20 ms before it is absorbed. Per-thread budgets are floored at
200 µs. Work that a server such as `io-sock` does on a client's behalf is not billed to that client. See README → Limitations.
