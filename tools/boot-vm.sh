#!/bin/bash
# Boot the image built by `tools/target.sh image` (~/keel-vm/output) without root:
# KVM, 2 vCPUs, user-mode networking with the target's ssh forwarded to localhost:2222.
# Port 2223 -> 2200: a management sshd that tools/remote.sh starts at priority 62, so the
# target stays reachable while experiments saturate every CPU at lower priorities.
# The target reaches the host at 10.0.2.2 (keeld's default telemetry address).
# Runs in the foreground; console log: ~/keel-vm/output/console.log
cd "${KEEL_VM:-$HOME/keel-vm}" || exit 1
pkill -f "qemu-system-x86_64.*keel-vm" 2>/dev/null; sleep 1
exec qemu-system-x86_64 -name keel-vm -enable-kvm -cpu host -smp 2 -m ${KEEL_RAM:-1024} -nographic \
  -kernel output/ifs.bin -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:2223-:2200 -device virtio-net-pci,netdev=net0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -serial file:output/console.log -monitor none
