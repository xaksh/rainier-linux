#!/usr/bin/env bash
# Boot the Rainier kernel on a Krait-shaped QEMU machine: ARMv7 Cortex-A15
# cores (closest QEMU model to Krait), two CPUs and 2 GiB of RAM like the Q5.
# QEMU has no MSM8960 model, so the guest uses QEMU's own "virt" device tree
# and PL011 console. Extra kernel arguments may be passed as $1.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
profile="${1:-qemu}"
images="$repo/artifacts/rainier"
[[ "$profile" != qemu ]] && images="$repo/artifacts/rainier-$profile"
cd "$images"
sha256sum --check --status SHA256SUMS
exec qemu-system-arm -machine virt,highmem=off -cpu cortex-a15 -smp 2 -m 2G -accel tcg \
    -kernel zImage -initrd probe-initramfs.cpio.gz \
    -append "console=ttyAMA0 rdinit=/init panic=-1 ${2:-}" \
    -display none -monitor none -serial stdio -net none -no-reboot
