#!/bin/sh
# The orchestrating shell must outrank the workloads it starts and stops (an AI pool at
# FIFO 40 on every CPU would otherwise starve it): re-run at priority 60 with QNX on(1).
[ -n "${KEEL_HI:-}" ] || KEEL_HI=1 exec on -p 60f /bin/sh "$0" "$@"
# The live demonstration for the video. One running system, nothing restarted:
#   1. native per-thread budgets, while the AI pool grows: the monitor starves
#   2. one write to /dev/keel puts the whole pool under a workload contract:
#      the monitor recovers, the AI keeps working, nothing is restarted or recompiled
#   3. an over-asking workload is refused by admission control, with the arithmetic
# The controller runs at 50, above the AI (the textbook arrangement), so the
# pole is not what this demo puts at risk: the safety monitor below the AI is.
# The pole-falling comparison is run-condition.sh (controller at 30).
#
#   demo-live.sh <viewer-host> [seconds]        WORKLOAD=infer as in run-condition.sh
set -u
VIEW=${1:?viewer host}; SECS=${2:-90}
BIN=${BIN:-/tmp/keel}; OUT=$BIN/results; mkdir -p "$OUT"
case ${WORKLOAD:-spin} in infer) POOL="$BIN/infer" ;; *) POOL="$BIN/keelprobe pool" ;; esac
STAMP=$(date -u +%Y%m%dT%H%M%S); RUN=$OUT/live-$STAMP
for p in keel_plant keeld keel_ctl keelprobe infer; do slay $p >/dev/null 2>&1; done
sleep 1
$BIN/keeld -t "$VIEW:7402" -l "$RUN.keeld.jsonl" &
i=0; while [ ! -e /dev/keel ] && [ $i -lt 50 ]; do sleep 1; i=$((i + 1)); done
[ -e /dev/keel ] || { echo "keeld did not register /dev/keel" >&2; exit 1; }
NCPU=$(sed -n 's/.*cpus=\([0-9]*\).*/\1/p' /dev/keel | head -1)
BUDGET_US=$((60 * NCPU * 10000 / 100 / 2)); [ $BUDGET_US -gt 9500 ] && BUDGET_US=9500
kw() { echo "$1" > /dev/keel || { echo "/dev/keel refused: $1" >&2; cat /dev/keel >&2; exit 1; }; }
kw "contract name=control role=control prio=50 reserve=1ms/5ms"
kw "contract name=monitor role=safety prio=20 reserve=2ms/20ms"
kw "contract name=perception role=ai prio=40 low=5 limit=60% period=10ms"
kw "mode observe"
{ echo "demo-live stamp=$STAMP seconds=$SECS"; echo "uname=$(uname -a)"; echo "ncpu=$NCPU"
  echo "workload=${WORKLOAD:-spin} native per-thread budget ${BUDGET_US}us/10000us (60% for 2 threads)"
  echo "prio: plant=63 keeld=62 control=50 ai=40 monitor=20"; } > "$RUN.config.txt"
$BIN/keel_plant -d "$SECS" -c live -o "$OUT" -n "$(basename "$RUN")" -t "$VIEW:7403" &
$BIN/keel_ctl --prio 50 & kw "attach control $!"
$BIN/keelprobe ctl "$SECS" 20 20 2 > "$RUN.monitor.csv" & kw "attach monitor $!"
sleep 3
# The AI program is unmodified: keel-run puts it under the contract before its first instruction.
echo ">>> $BIN/keel-run perception $POOL 2 8 3000 40 $BUDGET_US 10000"
$BIN/keel-run perception $POOL 2 8 3000 40 $BUDGET_US 10000 > "$RUN.pool.txt" &

echo ">>> native sporadic, ${BUDGET_US} us per thread: watch the monitor as the AI pool grows"
sleep 25
echo ">>> echo \"mode keel\" > /dev/keel"
kw "mode keel"
sleep 20
echo ">>> echo \"contract name=mapping role=ai prio=45 low=5 limit=50% period=10ms\" > /dev/keel"
echo "contract name=mapping role=ai prio=45 low=5 limit=50% period=10ms" > /dev/keel || echo "(refused, as intended)"
cat /dev/keel
wait
