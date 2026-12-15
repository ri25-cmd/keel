# Codelab: give an unmodified thread pool a CPU budget on QNX 8.0

**Time:** 30 minutes. **You need:** QNX SDP 8.0, a QNX 8.0 x86_64 QEMU target (`mkqnximage`), and root on the target.

> **Sample output.** Every output block below was printed by these tools on QNX 8.0.0 x86_64 (2 vCPUs, QEMU/KVM)
> on 15 Dec 2026. The full files are in `results/raw/`.

## What you will learn

- Why a correct `SCHED_SPORADIC` budget stops being correct when a process adds threads.
- How to find and re-schedule another process's threads with `/proc/<pid>/ctl`, `DCMD_PROC_TIDSTATUS` and `SchedSet()`.
- How to measure a process's CPU share with `ClockId()`.
- How to write a workload contract to `/dev/keel` and watch admission control reject one that does not fit.

## 0. Check a contract before you have a target

`keel-admit` compiles `qnx/keeld.c` itself, so it runs keeld's real parser, admission test and budget split on
your host. This output is real (configuration arithmetic, not a QNX measurement):

```sh
tools/keel-admit -c 2 examples/robot.conf        # exit 0: every contract admitted
tools/keel-admit -c 4 examples/overcommit.conf   # exit 1: the 'mapping' contract is refused
```

```text
  6  REJECTED  contract name=mapping    role=ai      prio=45 low=5 limit=50% period=10ms
           REJECTED mapping: reserve 'control' at prio 30: control 0.20 + perception 2.40 + mapping 2.00 = 4.60 CPU > 0.90 x 4 CPU
```

Put it in CI: a contract change that would starve a reserve fails the build.

## 1. Build and deploy

On the host (WSL/Ubuntu or Linux):

```sh
source ~/qnx800/qnxsdp-env.sh
tools/target.sh image      # boots a headless QEMU target in ~/keel-vm
tools/target.sh build      # qcc -Vgcc_ntox86_64: keeld, keel_ctl, keel_plant, keelprobe, infer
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
create,52992208743,3,policy=SPORADIC,prio=40        # results/raw/probe-20261215T155126.txt (R5)
```

Plot `victim.csv` against the `create` times. If new threads inherit the sporadic budget, every thread adds
another 30% of a CPU at priority 40. The pool's total therefore grows with its size, and the victim's share
falls. This is experiment R5 in `experiment/EXPERIMENT.md`.

```text
t_s,cpu_share_pct_of_2_cpus      # victim share; pool: 2 threads, then 3, then 4 at t = 6 s
1,45.3
3,39.5
5,47.7
7,0.1
8,0.0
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
  tid 1 -> policy 4 (SPORADIC=4) prio 40 low 5
  tid 2 -> policy 4 (SPORADIC=4) prio 40 low 5
  tid 3 -> policy 4 (SPORADIC=4) prio 40 low 5
capped 3 threads; keelprobe now exits - enforcement is the kernel's
# victim share before the cap: 0.0 %; after it: 61-63 % (R1)
```

Read the code in `experiment/keelprobe.c` (`for_each_thread`, `cap_one`).

## 4. Make it a contract: keeld and /dev/keel

`keeld` (run as root: `/dev/keel` is 0600) repeats step 3 every 20 ms for each workload under contract. It divides one **workload** budget across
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
keeld  mode=keel  cpus=2  bound=0.90             # results/raw/keel-20261215T155452-s1.keel.txt, end of run
monitor      safety   prio 20  threads  2  cpu   5.0%  ok
perception   ai       prio 40  threads  9  cpu  83.8%  violated 83.8% > 60% while 'control' starved
    pid 2068504 tid 1 SPORADIC 40 budget 1333 us
    pid 2068504 tid 2 SPORADIC 5 budget 1333 us      # budget spent: now at the low priority
```

Note what keeld reports at the end of that run: the AI's total is 83.8 %, not 60 %. A spent budget drops a thread
to the low priority, where it keeps using CPU nobody else is using (a sporadic budget is a ceiling under
contention, not a cap). keeld flags it because the controller, below the AI, got 5.8 % of the 10 % it reserved.
Read README *Results* for what that cost.


As the pool grows from 2 to 8 threads, each thread's budget shrinks and the total stays constant. With 2 CPUs and a
60% limit, the total is 12 ms per 10 ms: 6 ms each at 2 threads and 1.5 ms each at 8. This division is tested on
Linux by `tests/run.sh`. Whether the kernel holds it is what step 2's measurement checks.

## 5. Your own program, unmodified

`keel-run` attaches its own pid to a contract and then `exec`s your program, which keeps that pid. The program is
under contract from its first instruction; every thread it creates later is absorbed within 20 ms.

```sh
./keel-run perception ./infer 2 8 3000 40 > infer.txt &    # a real dense-NN pool that has no KEEL code in it
cat /dev/keel
```

`infer` prints `work,<mono_ns>,<threads>,<frames>` once a second: useful throughput under the contract.

```text
work,19262138127,2,7152                          # results/raw/keel-20261215T160623-s1.pool.txt
```

## 6. Admission control

Ask for more than fits:

```sh
echo "contract name=perception role=ai prio=40 low=5 limit=80% period=10ms" > /dev/keel
# sh: write error: No space left on device   (ENOSPC)
cat /dev/keel | tail -1
```

```text
REJECTED perception: reserve 'monitor' at prio 20: control 0.20 + monitor 0.10 + perception 1.60 = 1.90 CPU > 0.90 x 2 CPU
```

This rejection line is produced by keeld's admission logic, shown here for 2 CPUs; `keel-admit -c 2` prints the same
line on the host. On a target it uses that target's CPU count. The old 60% contract stays in force.

## 7. What this does not give you

Admission is a utilisation test with a margin, not a schedulability proof. `/proc` is a debugging interface. A new
thread runs on its inherited parameters for up to 20 ms before it is absorbed. Per-thread budgets are floored at
200 µs. Work that a server such as `io-sock` does on a client's behalf is not billed to that client. See README → Limitations.
