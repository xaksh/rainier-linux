#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build rainier_deep.ko in WSL against the built kernel; prints where it is.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux
work="$cache/deep-mod"        # no spaces in the path
mkdir -p "$work"
for f in rainier_deep.c Makefile; do tr -d '\r' < "$here/$f" > "$work/$f"; done
make -C "${1:-$cache/rainier-kernel-7.3.8}" M="$work" ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- W=1 modules
ls -l "$work/rainier_deep.ko"
