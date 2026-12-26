#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the camera driver module and the camera app into artifacts/camera.
# The app needs Rust: rustup target add armv7-unknown-linux-gnueabihf
# Run in WSL after scripts/build-rainier-kernel.sh; pass its kernel build
# directory if it is not the default one.  To install on the phone:
#   rainier_cam.ko      /lib/modules/$(uname -r)/extra/, then depmod
#   camera              /usr/local/bin/, and a link: ln -s camera /usr/local/bin/photo
#   rainier-vb6955.bin  /lib/firmware/ (from scripts/extract-vb6955-patch.py)
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
kernel=${1:-$cache/rainier-kernel-7.3.8}
cross=${CROSS_COMPILE:-arm-linux-gnueabihf-}
out="$repo/artifacts/camera"
work="$cache/cam-mod"        # the kernel's make cannot handle spaces in paths
[[ -f "$kernel/Module.symvers" ]] || { echo "No built kernel in $kernel" >&2; exit 1; }
mkdir -p "$out" "$work"
cp "$repo/kernel/rainier_cam.c" "$work/"
echo 'obj-m := rainier_cam.o' > "$work/Makefile"
make -C "$kernel" M="$work" ARCH=arm CROSS_COMPILE="$cross" W=1 modules
cp "$work/rainier_cam.ko" "$out/"
export PATH="$HOME/.cargo/bin:$PATH" CARGO_TARGET_DIR="$cache/camera-target"
target=armv7-unknown-linux-gnueabihf
(cd "$repo/tools/camera" && cargo build --locked --release --target "$target")
cp "$CARGO_TARGET_DIR/$target/release/camera" "$out/"
echo "Built $out/rainier_cam.ko and $out/camera"
