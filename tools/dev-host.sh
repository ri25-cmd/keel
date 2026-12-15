#!/bin/bash
# Development loop on Linux/WSL, no QNX: host physics + Linux build of keel_ctl.
# Labelled "PLANT ON HOST · DEVELOPMENT MODE" in the UI; never used for results.
#   tools/dev-host.sh start|stop
HERE=$(cd "$(dirname "$0")/.." && pwd)
export PATH=$HOME/.local/node-v22.18.0-linux-x64/bin:$PATH
case "${1:-start}" in
  start)
    pkill -f host/plant.mjs; pkill -x keel_ctl; sleep 0.3
    mkdir -p /tmp/keel-dev
    [ -x /tmp/keel-dev/keel_ctl ] || gcc -O2 -o /tmp/keel-dev/keel_ctl "$HERE/qnx/keel_ctl.c" -lm 2>/tmp/keel-dev/build.log || cp ~/keel-run/keel_ctl /tmp/keel-dev/
    nohup node "$HERE/host/plant.mjs" --ctl 127.0.0.1:7401 "${@:2}" > /tmp/keel-dev/plant.log 2>&1 &
    sleep 1; nohup /tmp/keel-dev/keel_ctl --plant 127.0.0.1 > /tmp/keel-dev/ctl.log 2>&1 &
    sleep 1; curl -s -X POST localhost:8080/api/reset >/dev/null   # start balanced, with the controller already running
    cat /tmp/keel-dev/plant.log ;;
  stop) pkill -f host/plant.mjs; pkill -x keel_ctl ;;
esac
