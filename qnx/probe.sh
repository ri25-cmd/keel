#!/bin/sh
# The orchestrating shell must outrank the workloads it starts and stops (an AI pool at
# FIFO 40 on every CPU would otherwise starve it): re-run at priority 60 with QNX on(1).
[ -n "${KEEL_HI:-}" ] || KEEL_HI=1 exec on -p 60f /bin/sh "$0" "$@"
# Part A of experiment/EXPERIMENT.md, run unattended on the QNX target.
# Answers, with native QNX 8.0 only (no keeld), whether KEEL's premise holds.
# Raw keelprobe output goes to $OUT/probe-<stamp>.txt; nothing is summarised here.
#
#   probe.sh            (as root, from /tmp/keel)
set -u
BIN=${BIN:-/tmp/keel}; OUT=$BIN/results; mkdir -p "$OUT"
LOG=$OUT/probe-$(date -u +%Y%m%dT%H%M%S).txt
P=$BIN/keelprobe
for p in keel_plant keeld keel_ctl keelprobe; do slay $p >/dev/null 2>&1; done
sleep 1
exec > "$LOG" 2>&1
echo "# keelprobe Part A  $(uname -a)"
pidin info | head -5
NCPU=$($P share $$ 1 | sed -n 's/.*_of_\([0-9]*\)_cpus.*/\1/p')
echo "# NCPU=$NCPU"

echo "## R1: external SchedSet(SCHED_SPORADIC) on another process's threads"
echo "## victim: $NCPU spinners FIFO 10; rogue: $NCPU spinners FIFO 40; cap rogue at 3 ms / 10 ms per thread"
$P hog "$NCPU" 10 > /dev/null & V=$!
$P hog "$NCPU" 40 > /dev/null & R=$!
sleep 1
echo "### victim share, rogue uncapped (expect ~0)"; $P share $V 3
echo "### cap (keelprobe exits after applying it: R2)"; $P cap $R 3000 10000 40 5
echo "### victim share, rogue capped (expect ~70: rogue holds 30% per CPU)"; $P share $V 5
echo "### rogue share, capped (expect ~30)"; $P share $R 5

echo "## R7: re-applying an identical budget at 100 Hz (expect victim within 3 points of R1)"
$P recap $R 3000 10000 100 6 40 > /dev/null & RC=$!
$P share $V 5
wait $RC 2>/dev/null

echo "## R3: capped rogue alone (expect > 90: budget-exhausted threads still use idle CPU at low prio)"
kill $V; sleep 1
$P share $R 5
kill $R; sleep 1

echo "## R5: native sporadic, growing pool 2 -> 8 threads, creator SPORADIC 6 ms / 10 ms (sized for 2 threads)"
echo "## the decisive question: does the victim's share fall as threads are added?"
$P hog "$NCPU" 10 > /dev/null & V=$!
$P pool 2 8 3000 40 6000 10000 & POOL=$!
$P share $V 24
kill $POOL $V; sleep 1

echo "## R6: external cap at 2 threads, then growth: do new threads inherit or escape the cap?"
$P hog "$NCPU" 10 > /dev/null & V=$!
$P pool 2 8 3000 40 & POOL=$!
sleep 1; $P cap $POOL 6000 10000 40 5
$P share $V 24
kill $POOL $V
echo "# done"
