#!/usr/bin/env bash
set -euo pipefail

# The toolchain generates debugger paths for the host. The guest uses neither.
target=${1:?Buildroot must pass its target directory}
[[ "$target" == */target && -d "$target/usr/lib" ]]
rm -f -- "$target/usr/lib/libstdc++.so.6.0.32-gdb.py"
