#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build rainier_pc.ko in WSL against the built kernel; prints where it is.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
kernel=${1:-$cache/rainier-kernel-7.3.8}
work="$cache/pc-mod"          # no spaces in the path
mkdir -p "$work"
for f in rainier_pc_main.c rainier_pc_smc.S Makefile; do tr -d '\r' < "$here/$f" > "$work/$f"; done
make -C "$kernel" M="$work" ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- W=1 modules
ls -l "$work/rainier_pc.ko"
