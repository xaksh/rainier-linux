#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo/artifacts/qemu"
sha256sum --check --status SHA256SUMS
exec qemu-system-arm -machine vexpress-a9 -m 256M -accel tcg \
    -kernel zImage -dtb vexpress-v2p-ca9.dtb -initrd rootfs.cpio.gz \
    -append 'console=ttyAMA0 rdinit=/init panic=-1' \
    -display none -monitor none -serial stdio -net none -no-reboot
