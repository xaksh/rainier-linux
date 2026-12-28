#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the notification LED module into artifacts/led. Run in WSL after
# scripts/build-rainier-kernel.sh; pass its kernel build directory if it is not
# the default one. Install: /lib/modules/$(uname -r)/extra/, then depmod.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
kernel=${1:-$cache/rainier-kernel-7.3.8}
out="$repo/artifacts/led"
work="$cache/led-mod"        # the kernel's make cannot handle spaces in paths
[[ -f "$kernel/Module.symvers" ]] || { echo "No built kernel in $kernel" >&2; exit 1; }
mkdir -p "$out" "$work"
tr -d '\r' < "$repo/kernel/rainier_led.c" > "$work/rainier_led.c"
echo 'obj-m := rainier_led.o' > "$work/Makefile"
make -C "$kernel" M="$work" ARCH=arm CROSS_COMPILE="${CROSS_COMPILE:-arm-linux-gnueabihf-}" W=1 modules
cp "$work/rainier_led.ko" "$out/"
echo "Built $out/rainier_led.ko"
