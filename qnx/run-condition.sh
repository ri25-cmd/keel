#!/bin/sh
# The orchestrating shell must outrank the workloads it starts and stops (an AI pool at
# FIFO 40 on every CPU would otherwise starve it): re-run at priority 60 with QNX on(1).
[ -n "${KEEL_HI:-}" ] || KEEL_HI=1 exec on -p 60f /bin/sh "$0" "$@"
# Run one experimental condition on the QNX target. Everything that decides the
# outcome runs here: plant (physics), controller, AI workload and keeld. The
# host only receives telemetry for display.
#
#   run-condition.sh <control-first|priority|native-sporadic|keel> <viewer-host> [seconds] [seed]
#   WORKLOAD=infer run-condition.sh ...     AI pool = $BIN/infer (real NN frames)
#                                           instead of keelprobe pool (spinning)
#
# Same binaries, same seed, same initial tilt and same workload in every
# condition; only the scheduling arrangement differs:
#   control-first    controller at prio 50, above the AI (40)
#   priority         controller 30, AI pool 40 FIFO
#   native-sporadic  as priority; the pool's creating thread is SCHED_SPORADIC
#                    and new threads inherit it. Budget per thread is what a
#                    60% contract gives 2 threads on this machine:
#                    min(60% x NCPU x 10 ms / 2, 9.5 ms) per 10 ms
#   keel             as priority; keeld enforces a 60% workload contract
# keeld runs in every condition (observe mode outside "keel"), so measurement
# and its overhead are identical. Workloads, identical in every condition:
#   control     keel_ctl, prio 30 (50 in control-first), 200 Hz, 1 ms CPU per cycle
#   monitor     keelprobe ctl, prio 20, 50 Hz, 2 ms CPU per cycle: a second real-time
#               duty (safety monitor) that also has a deadline, below the AI
#   perception  pool at prio 40: 2 threads at t=+3 s, one more every 3 s up to 8,
#               default (inherited) thread attributes
set -u
COND=${1:?condition}; VIEW=${2:?viewer host}; SECS=${3:-40}; SEED=${4:-7}
case $COND in control-first|priority|native-sporadic|keel) ;; *) echo "unknown condition $COND" >&2; exit 2 ;; esac
BIN=${BIN:-/tmp/keel}; DEST=$BIN/results; mkdir -p "$DEST"
# Record into /dev/shmem (RAM, served by the kernel): when the AI saturates every CPU at
# prio 40, the disk driver's interrupt thread does not run, and a writer to /tmp blocks
# (measured: 87 s in R5). The run is copied to $DEST after the AI is stopped.
OUT=/dev/shmem/keel-run; rm -rf "$OUT"; mkdir -p "$OUT"
CTL_PRIO=${CTL_PRIO:-30}; [ "$COND" = control-first ] && CTL_PRIO=50   # CTL_PRIO=50 with keel: priority plus a contract
AI_PRIO=40; MON_PRIO=20; LIMIT=60; PERIOD_US=${PERIOD_US:-10000}   # contract period (2 ms measured worse on QEMU: results/raw/keel-20261215T160827-s1)
case ${WORKLOAD:-spin} in
  infer) POOL="$BIN/infer" ;;
  *)     POOL="$BIN/keelprobe pool" ;;
esac
STAMP=$(date -u +%Y%m%dT%H%M%S)
RUN=$OUT/$COND-$STAMP-s$SEED

# Clean slate: nothing from a previous run may still hold CPU or /dev/keel.
for p in keel_plant keeld keel_ctl keelprobe infer; do slay $p >/dev/null 2>&1; done
sleep 1

$BIN/keeld -t "$VIEW:7402" -l "$RUN.keeld.jsonl" &
KEELD=$!
i=0; while [ ! -e /dev/keel ] && [ $i -lt 50 ]; do sleep 1; i=$((i + 1)); done
[ -e /dev/keel ] || { echo "keeld did not register /dev/keel" >&2; exit 1; }

NCPU=$(sed -n 's/.*cpus=\([0-9]*\).*/\1/p' /dev/keel | head -1)
[ -n "$NCPU" ] || NCPU=$($BIN/keelprobe share $$ 1 | sed -n 's/.*_of_\([0-9]*\)_cpus.*/\1/p')
BUDGET_US=$((LIMIT * NCPU * PERIOD_US / 100 / 2)); [ $BUDGET_US -gt $((PERIOD_US * 95 / 100)) ] && BUDGET_US=$((PERIOD_US * 95 / 100))

kw() { echo "$1" > /dev/keel || { echo "/dev/keel refused: $1" >&2; cat /dev/keel >&2; exit 1; }; }
kw "contract name=control role=control prio=$CTL_PRIO reserve=1ms/5ms"
kw "contract name=monitor role=safety prio=$MON_PRIO reserve=2ms/20ms"
kw "contract name=perception role=ai prio=$AI_PRIO low=5 limit=$LIMIT% period=$((PERIOD_US / 1000))ms"
if [ "$COND" = keel ]; then kw "mode keel"; else kw "mode observe"; fi

{
  echo "condition=$COND seed=$SEED seconds=$SECS stamp=$STAMP"
  echo "uname=$(uname -a)"
  echo "ncpu=$NCPU"
  echo "workload=${WORKLOAD:-spin} pool=$POOL"
  echo "prio: plant=63 keeld=62 telemetry=61 control=$CTL_PRIO ai=$AI_PRIO monitor=$MON_PRIO"
  echo "contract: perception limit=$LIMIT% period=${PERIOD_US}us low=5 (enforced only in keel)"
  [ "$COND" = native-sporadic ] && echo "native-sporadic: ${BUDGET_US}us/${PERIOD_US}us per thread, low=5, inherited by new threads"
} > "$RUN.config.txt"

$BIN/keel_plant -d "$SECS" -s "$SEED" -c "$COND" -o "$OUT" -n "$(basename "$RUN")" -t "$VIEW:7403" &
PLANT=$!
$BIN/keel_ctl --prio $CTL_PRIO &
kw "attach control $!"
$BIN/keelprobe ctl "$SECS" $MON_PRIO 20 2 > "$RUN.monitor.csv" &
kw "attach monitor $!"
sleep 3                                   # plant settles under control

case $COND in
  native-sporadic) $POOL 2 8 3000 $AI_PRIO $BUDGET_US $PERIOD_US > "$RUN.pool.txt" & ;;
  *)               $POOL 2 8 3000 $AI_PRIO > "$RUN.pool.txt" & ;;
esac
AIPID=$!
# Watchdog: the AI is stopped when the run is over even if something below blocks.
( sleep $((SECS + 5)); kill -9 $AIPID 2>/dev/null ) & WD=$!   # shell builtin: no process to spawn
kw "attach perception $AIPID"

wait $PLANT                               # the plant ends the run after $SECS
cat /dev/keel > "$RUN.keel.txt"
for p in keelprobe infer keel_ctl; do slay $p >/dev/null 2>&1; done
kill $KEELD 2>/dev/null; wait $KEELD 2>/dev/null
kill $WD 2>/dev/null
cp "$OUT"/* "$DEST"/ && rm -rf "$OUT"
RUN=$DEST/$(basename "$RUN")
echo "run complete: $RUN.*"
