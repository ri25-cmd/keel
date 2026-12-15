#!/bin/bash
# From an installed SDP to a first complete, genuine comparison, unattended:
#   build -> boot the QEMU target -> deploy -> Part A probe -> one run of each
#   condition with the real NN workload (infer) -> fetch -> summary.
# Each stage stops the pipeline if it fails; rerun from a stage with: tools/pipeline.sh <stage>
#   stages: build image deploy probe compare fetch summary
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd); T=$HERE/tools/target.sh
SECS=${SECS:-40}; SEED=${SEED:-1}
stage() { echo; echo "######## $1  $(date -u +%T)"; }
from=${1:-build}; go=0
for s in build image deploy probe compare fetch summary; do
  [ "$s" = "$from" ] && go=1; [ $go = 1 ] || continue
  case $s in
    build)   stage build;   "$T" build ;;
    image)   stage image;   "$T" image; for i in $(seq 1 60); do ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=2 -o LogLevel=ERROR root@"$("$T" ip)" uname -a 2>/dev/null && break; sleep 3; done ;;
    deploy)  stage deploy;  "$T" deploy ;;
    probe)   stage probe;   "$T" probe ;;
    compare) stage compare
             for c in native-sporadic keel control-first priority; do echo "== $c (infer, seed $SEED)"; WORKLOAD=infer "$T" run "$c" "$SECS" "$SEED"; done ;;
    fetch)   stage fetch;   "$T" fetch ;;
    summary) stage summary; PATH=$HOME/.local/node-v22.18.0-linux-x64/bin:$PATH node "$HERE/tools/summarize.mjs" "$HERE/results/raw" | tee "$HERE/results/SUMMARY.md" ;;
  esac
done
