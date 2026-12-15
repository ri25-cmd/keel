#!/bin/bash
# Build the KEEL binaries for QNX 8.0 x86_64 and deploy them to the QEMU target.
# Run in WSL/Ubuntu after installing SDP 8.0 into ~/qnx800.
#
#   tools/target.sh image     build and boot a QEMU target in ~/keel-vm (headless)
#   tools/target.sh build     cross-compile keeld, keel_ctl, keelprobe
#   tools/target.sh deploy    copy binaries and scripts to /tmp/keel on the target
#   tools/target.sh run <condition> [secs] [seed]   run one condition on the target
#   tools/target.sh fetch     copy raw results from the target into results/raw
#   tools/target.sh ssh       open a root shell on the target
#   tools/target.sh hostip    print the address the target should use for the host
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
VM=${KEEL_VM:-$HOME/keel-vm}
OUT=$HERE/build/x86_64
# shellcheck disable=SC1090
source "${QNX_ENV:-$HOME/qnx800/qnxsdp-env.sh}" >/dev/null

ip_of_target() { (cd "$VM" && mkqnximage --getip); }
SSH_OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)

case "${1:-}" in
  image)
    mkdir -p "$VM" && cd "$VM"
    mkqnximage --type=qemu --arch=x86_64 --run=-h
    echo "target ip: $(mkqnximage --getip)"
    ;;
  build)
    mkdir -p "$OUT"
    for p in keeld keel_ctl keel_plant; do qcc -Vgcc_ntox86_64 -O2 -Wall -o "$OUT/$p" "$HERE/qnx/$p.c" -lm; done
    qcc -Vgcc_ntox86_64 -O2 -Wall -o "$OUT/keelprobe" "$HERE/experiment/keelprobe.c"
    ls -l "$OUT"
    ;;
  deploy)
    IP=$(ip_of_target)
    ssh "${SSH_OPTS[@]}" root@"$IP" mkdir -p /tmp/keel
    scp "${SSH_OPTS[@]}" "$OUT"/* "$HERE/qnx/run-condition.sh" root@"$IP":/tmp/keel/
    ssh "${SSH_OPTS[@]}" root@"$IP" chmod +x /tmp/keel/*
    echo "deployed to $IP:/tmp/keel"
    ;;
  fetch)
    mkdir -p "$HERE/results/raw"
    scp "${SSH_OPTS[@]}" -r root@"$(ip_of_target)":/tmp/keel/results/. "$HERE/results/raw/"
    ls "$HERE/results/raw" | tail
    ;;
  run)
    shift; IP=$(ip_of_target)
    ssh "${SSH_OPTS[@]}" root@"$IP" /tmp/keel/run-condition.sh "$1" "$("$0" hostip)" "${2:-40}" "${3:-7}"
    ;;
  ssh) exec ssh "${SSH_OPTS[@]}" root@"$(ip_of_target)" ;;
  hostip)
    # The host address on the target's subnet: the local address the kernel would use to reach it.
    ip route get "$(ip_of_target)" | sed -n 's/.* src \([0-9.]*\).*/\1/p'
    ;;
  *) sed -n '2,10p' "$0"; exit 2 ;;
esac
