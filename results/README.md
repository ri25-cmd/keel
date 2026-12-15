# results/

Everything here was produced by a run. Nothing is edited by hand.

```
results/
  raw/                         copied unmodified from the target by `tools/target.sh fetch`
  run-<condition>-<iso>.json   host-side recordings from the workstation (plant.mjs /api/record)
```

## One run on the target = one stem

`run-condition.sh` names every file of a run `<condition>-<UTC stamp>-s<seed>`. Here, `<condition>` is one of
`control-first`, `priority`, `native-sporadic` or `keel`.

| File | Written by | Content |
|---|---|---|
| `<stem>.json` | `keel_plant` | Run summary: condition, seed, duration, whether balance was lost and when, controller cycles and misses |
| `<stem>.csv` | `keel_plant` | Plant trace: time, cart and pole state, applied force, command arrivals |
| `<stem>.keeld.jsonl` | `keeld -l` | One line per 250 ms window: per-workload CPU share, threads, policy, budget, contract status. `{"event":"apply",…}` lines record each `SchedSet`, on `CLOCK_MONOTONIC` |
| `<stem>.monitor.csv` | `keelprobe ctl` | Safety monitor, one line per second: `t_s,periods,misses,miss_pct,worst_late_us,ms_since_last_period` |
| `<stem>.pool.txt` | `keelprobe pool` | `create,<mono_ns>,<n>,policy=…,prio=…` per new thread; `work,<mono_ns>,<threads>,<units>` per second (useful AI throughput) |
| `<stem>.keel.txt` | `cat /dev/keel` | keeld's contract table at the end of the run |

Enforcement delay for a new thread = its `apply` time in `.keeld.jsonl` minus its `create` time in `.pool.txt`.
Both use the same monotonic clock.

## Provenance

Record these with each batch in `raw/ENV.txt`: the QNX build (`uname -a` on the target), the vCPU count, the QEMU
command line and the host load. Results from QEMU show KEEL's behaviour on a virtual target. They are not QNX
performance figures for real hardware.
