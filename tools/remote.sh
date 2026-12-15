#!/bin/bash
# Helpers for the rootless target (tools/boot-vm.sh): wait for ssh, run a command detached
# on the target (so a busy target cannot stall the ssh session), wait for a file to appear.
#   tools/remote.sh wait            wait until the target answers ssh
#   tools/remote.sh x '<cmd>'       run a command, print its output
#   tools/remote.sh bg '<cmd>'      start a command detached on the target
#   tools/remote.sh until '<file>' [secs]   wait until a file exists on the target
P=${KEEL_SSH_PORT:-2223}
S=(ssh -i "$HOME/.ssh/keel_qnx" -p $P -o ConnectTimeout=5 -o ServerAliveInterval=5 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
case "$1" in
  mgmt)  # start the priority-62 management sshd on port 2200 (through the stock sshd on 2222)
         KEEL_SSH_PORT=2222 bash "$0" x "pidin -p sshd ar | grep -q 2200 || on -p 62 /system/bin/sshd -f /system/etc/ssh/sshd_config -p 2200"; sleep 1; KEEL_SSH_PORT=2223 bash "$0" x "echo mgmt-ok" ;;
  wait)  for i in $(seq 1 60); do ssh -i "$HOME/.ssh/keel_qnx" -p 2222 -o ConnectTimeout=5 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1 true 2>/dev/null && exit 0; sleep 3; done; echo "target not answering"; exit 1 ;;
  x)     "${S[@]}" "$2" ;;
  bg)    "${S[@]}" "nohup sh -c '$2' >/dev/null 2>&1 </dev/null &" ;;
  until) end=$((SECONDS + ${3:-600})); while [ $SECONDS -lt $end ]; do "${S[@]}" "test -e $2" 2>/dev/null && exit 0; sleep 5; done; echo "timeout waiting for $2"; exit 1 ;;
esac
