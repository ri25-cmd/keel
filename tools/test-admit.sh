#!/bin/sh
# Golden checks for the host tool: robot.conf is admitted, overcommit.conf is refused
# with keeld's arithmetic, and the budget table holds the workload total constant.
set -u; cd "$(dirname "$0")/.."; fail=0
check() { if eval "$2"; then echo "ok    $1"; else echo "FAIL  $1"; fail=1; fi; }
out=$(tools/keel-admit -c 2 examples/robot.conf); rc=$?
check "robot.conf admitted (exit 0)" '[ $rc -eq 0 ]'
check "keel holds 1.20 CPU at 8 threads" 'echo "$out" | grep -Eq "^ +8 +6.00 ms +2.00 OVER +1.50 ms +1.20"'
check "native exceeds the contract at 3 threads" 'echo "$out" | grep -Eq "^ +3 .*1.80 OVER"'
out=$(tools/keel-admit -c 4 examples/overcommit.conf); rc=$?
check "overcommit.conf refused (exit 1)" '[ $rc -eq 1 ]'
check "refusal carries the arithmetic" 'echo "$out" | grep -q "control 0.20 + perception 2.40 + mapping 2.00 = 4.60 CPU > 0.90 x 4 CPU"'
out=$(echo "contract name=x prio=99 limit=10%" | tools/keel-admit -); rc=$?
check "invalid priority is an error" 'echo "$out" | grep -q "prio must be 1..63"'
exit $fail
