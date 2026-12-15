#!/bin/sh
# Run one experimental condition on the QNX target. Everything that decides the
# outcome runs here: plant (physics), controller, AI workload and keeld. The
# host only receives telemetry for display.
#
#   run-condition.sh <control-first|priority|native-sporadic|keel> <viewer-host> [seconds] [seed]
#
# Same binaries, same seed, same initial tilt and same workload in every
# condition; only the scheduling arrangement differs:
#   control-first    controller at prio 50, above the AI (40)
#   priority         controller 30, AI pool 40 FIFO
#   native-sporadic  as priority; the pool's creating thread is SCHED_SPORADIC,
#                    budget sized for its 2 starting threads (6 ms / 10 ms each)
#   keel             as priority; keeld enforces a 60% workload contract
# Workloads, identical in every condition:
#   control     keel_ctl, prio 30 (50 in control-first), 200 Hz, 1 ms CPU per cycle
#   monitor     keelprobe ctl, prio 20, 50 Hz, 2 ms CPU per cycle: a second real-time
#               duty (safety monitor) that also has a deadline, below the AI
#   perception  keelprobe pool, prio 40: 2 spinning threads at t=+3 s, one more every
#               3 s up to 8, default (inherited) thread attributes
set -u
COND=${1:?condition}; VIEW=${2:?viewer host}; SECS=${3:-40}; SEED=${4:-7}
BIN=${BIN:-/tmp/keel}; OUT=$BIN/results; mkdir -p "$OUT"
CTL_PRIO=30; [ "$COND" = control-first ] && CTL_PRIO=50
STAMP=$(date -u +%Y%m%dT%H%M%S)

for p in keel_plant keeld keel_ctl keelprobe; do slay $p >/dev/null 2>&1; done
sleep 1
$BIN/keeld -t "$VIEW:7402" -l "$OUT/$COND-$STAMP-s$SEED.keeld.jsonl" &
sleep 1
echo "contract name=control role=control prio=$CTL_PRIO reserve=1ms/5ms" > /dev/keel
echo "contract name=monitor role=safety prio=20 reserve=2ms/20ms" > /dev/keel
echo "contract name=perception role=ai prio=40 low=5 limit=60% period=10ms" > /dev/keel
if [ "$COND" = keel ]; then echo "mode keel" > /dev/keel; else echo "mode observe" > /dev/keel; fi

$BIN/keel_plant -d "$SECS" -s "$SEED" -c "$COND" -o "$OUT" -t "$VIEW:7403" &
PLANT=$!
$BIN/keel_ctl --prio $CTL_PRIO &
echo "attach control $!" > /dev/keel
$BIN/keelprobe ctl "$SECS" 20 20 2 > "$OUT/$COND-$STAMP-s$SEED.monitor.csv" &
echo "attach monitor $!" > /dev/keel
sleep 3                                   # plant settles under control

case $COND in
  native-sporadic) $BIN/keelprobe pool 2 8 3000 40 6000 10000 > "$OUT/$COND-$STAMP-s$SEED.pool.txt" & ;;
  *)               $BIN/keelprobe pool 2 8 3000 40 > "$OUT/$COND-$STAMP-s$SEED.pool.txt" & ;;
esac
echo "attach perception $!" > /dev/keel

wait $PLANT                               # the plant ends the run after $SECS
cat /dev/keel > "$OUT/$COND-$STAMP-s$SEED.keel.txt"
for p in keelprobe keel_ctl keeld; do slay $p >/dev/null 2>&1; done
echo "run complete: $OUT/$COND-$STAMP-s$SEED.*"
