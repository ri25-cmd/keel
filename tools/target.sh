#!/bin/bash
# Build the KEEL binaries for QNX 8.0 x86_64 and deploy them to the QEMU target.
# Run in WSL/Ubuntu after installing SDP 8.0 into ~/qnx800.
#
#   tools/target.sh image     build and boot a QEMU target in ~/keel-vm (headless)
#   tools/target.sh build     cross-compile keeld, keel_ctl, keelprobe
#   tools/target.sh deploy    copy binaries and scripts to /tmp/keel on the target
#   tools/target.sh run <condition> [secs] [seed]   run one condition on the target
#   tools/target.sh probe     Part A: native feasibility probe (R1 R3 R5 R6 R7), then fetch
#   tools/target.sh matrix [seeds] [secs]   Part B: every condition x seeds 1..N, then fetch
#   tools/target.sh fetch     copy raw results from the target into results/raw
#   tools/target.sh ssh       open a root shell on the target
#   tools/target.sh hostip    print the address the target should use for the host
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
VM=${KEEL_VM:-$HOME/keel-vm}
OUT=$HERE/build/x86_64
# shellcheck disable=SC1090
source "${QNX_ENV:-$HOME/qnx800/qnxsdp-env.sh}" >/dev/null

# KEEL_TARGET=localhost-2222: the target booted by tools/boot-vm.sh (user-mode net, no root).
if [ "${KEEL_TARGET:-}" = localhost-2222 ]; then
  ip_of_target() { echo 127.0.0.1; }; PORT_OPT=(-o Port=2223)
else
  ip_of_target() { (cd "$VM" && mkqnximage --getip); }; PORT_OPT=()
fi
KEY=${KEEL_KEY:-$HOME/.ssh/keel_qnx}
SSH_OPTS=(-i "$KEY" -o ConnectTimeout=5 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR "${PORT_OPT[@]}")

case "${1:-}" in
  image)
    mkdir -p "$VM" && cd "$VM"
    [ -f "$KEY" ] || ssh-keygen -q -t ed25519 -N "" -C keel-qnx-target -f "$KEY"
    # 2 vCPUs: the fair-baseline arithmetic in run-condition.sh is derived from NCPU, and the
    # experiment is specified on 2 (docs/ARCHITECTURE.md). KEEL_IMAGE_OPTS adds mkqnximage options.
    mkqnximage --type=qemu --arch=x86_64 --cpu=2 --ssh-ident="$KEY.pub" ${KEEL_IMAGE_OPTS:-} --run=-h
    echo "target ip: $(mkqnximage --getip)"
    ;;
  build)
    mkdir -p "$OUT"
    mkdir -p "$HERE/results"
    { echo "# qcc build $(date -u +%FT%TZ)"; { qcc -V 2>&1 || true; } | head -4 || true; uname -a
      for p in keeld keel_ctl keel_plant; do echo "+ qcc $p"; qcc -Vgcc_ntox86_64 -O2 -Wall -o "$OUT/$p" "$HERE/qnx/$p.c" -lm -lsocket; done
      for p in keelprobe infer; do echo "+ qcc $p"; qcc -Vgcc_ntox86_64 -O2 -Wall -o "$OUT/$p" "$HERE/experiment/$p.c" -lm -lsocket; done
      file "$OUT"/* 2>/dev/null || ls -l "$OUT"; } 2>&1 | sed -e "s#$HOME#~#g" -e "s#$HERE#.#g" -e "s#^Linux [^ ]* #Linux (build-host) #" | tee "$HERE/results/build.log"
    test -x "$OUT/keeld" || { echo "build failed"; exit 1; }
    ls -l "$OUT"
    ;;
  deploy)
    IP=$(ip_of_target)
    ssh "${SSH_OPTS[@]}" root@"$IP" mkdir -p /tmp/keel
    scp "${SSH_OPTS[@]}" "$OUT"/* "$HERE"/qnx/*.sh "$HERE/qnx/keel-run" root@"$IP":/tmp/keel/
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
    ssh "${SSH_OPTS[@]}" root@"$IP" WORKLOAD="${WORKLOAD:-spin}" /tmp/keel/run-condition.sh "$1" "$("$0" hostip)" "${2:-40}" "${3:-7}"
    ;;
  probe)
    ssh "${SSH_OPTS[@]}" root@"$(ip_of_target)" /tmp/keel/probe.sh; "$0" fetch ;;
  matrix)
    shift; SEEDS=${1:-5}; SECS=${2:-40}
    for seed in $(seq 1 "$SEEDS"); do
      for c in control-first priority native-sporadic keel; do echo "== $c seed $seed"; "$0" run "$c" "$SECS" "$seed"; done
    done
    "$0" fetch ;;
  ip) ip_of_target ;;
  ssh) exec ssh "${SSH_OPTS[@]}" root@"$(ip_of_target)" ;;
  hostip)
    [ "${KEEL_TARGET:-}" = localhost-2222 ] && { echo 10.0.2.2; exit 0; }
    # The host address on the target's subnet: the local address the kernel would use to reach it.
    ip route get "$(ip_of_target)" | sed -n 's/.* src \([0-9.]*\).*/\1/p'
    ;;
  *) sed -n '2,10p' "$0"; exit 2 ;;
esac
