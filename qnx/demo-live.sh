#!/bin/sh
# The live demonstration for the video. One running system, nothing restarted:
#   1. native per-thread budgets, while the AI pool grows: the monitor starves
#   2. one write to /dev/keel puts the whole pool under a workload contract:
#      the monitor recovers, the AI keeps working, nothing is restarted or recompiled
#   3. an over-asking workload is refused by admission control, with the arithmetic
#
#   demo-live.sh <viewer-host> [seconds]
set -u
VIEW=${1:?viewer host}; SECS=${2:-90}
BIN=${BIN:-/tmp/keel}; OUT=$BIN/results; mkdir -p "$OUT"
STAMP=$(date -u +%Y%m%dT%H%M%S)
for p in keel_plant keeld keel_ctl keelprobe; do slay $p >/dev/null 2>&1; done
sleep 1
$BIN/keeld -t "$VIEW:7402" -l "$OUT/live-$STAMP.keeld.jsonl" &
sleep 1
echo "contract name=control role=control prio=50 reserve=1ms/5ms" > /dev/keel
echo "contract name=monitor role=safety prio=20 reserve=2ms/20ms" > /dev/keel
echo "contract name=perception role=ai prio=40 low=5 limit=60% period=10ms" > /dev/keel
echo "mode observe" > /dev/keel
$BIN/keel_plant -d "$SECS" -c live -o "$OUT" -t "$VIEW:7403" &
$BIN/keel_ctl --prio 50 & echo "attach control $!" > /dev/keel
$BIN/keelprobe ctl "$SECS" 20 20 2 > "$OUT/live-$STAMP.monitor.csv" & echo "attach monitor $!" > /dev/keel
sleep 3
$BIN/keelprobe pool 2 8 3000 40 6000 10000 > "$OUT/live-$STAMP.pool.txt" &
echo "attach perception $!" > /dev/keel

echo ">>> native sporadic: watch the monitor as the AI pool grows"
sleep 25
echo ">>> echo \"mode keel\" > /dev/keel"
echo "mode keel" > /dev/keel
sleep 20
echo ">>> echo \"contract name=mapping role=ai prio=45 low=5 limit=50% period=10ms\" > /dev/keel"
echo "contract name=mapping role=ai prio=45 low=5 limit=50% period=10ms" > /dev/keel || true
cat /dev/keel
wait
