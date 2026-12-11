#!/usr/bin/env bash
# Build the stageable launcher pieces: the bare-metal transfer stub (raw binary)
# and the ATAG list blob. Host-only: this never contacts or modifies a handset.
# The QNX root loader (boot/launcher/qnx_loader.c) is NOT built here -- it needs
# the QNX toolchain and is the irreversible execution step (docs/rainier-launcher.md).
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C
repo=$(cd "$(dirname "$0")/.." && pwd)
cross=${CROSS_COMPILE:-arm-linux-gnueabihf-}
out="$repo/artifacts/rainier-device"
mkdir -p "$out"

# 1. Transfer stub -> raw, position-independent binary the loader copies verbatim.
"${cross}gcc" -c -nostdlib -Wall -Wextra -Werror \
    -o "$out/handoff_head.o" "$repo/boot/launcher/handoff_head.S"
"${cross}objcopy" -O binary "$out/handoff_head.o" "$out/handoff_head.bin"
rm -f "$out/handoff_head.o"

# 2. ATAG list blob at 0x90000100 (host endianness == little, matches target).
# Build+run the host tool in a temp dir (artifacts/ may be a noexec mount).
atag_tmp=$(mktemp -d)
trap 'rm -rf -- "$atag_tmp"' EXIT
cc -O2 -Wall -Wextra -Werror -o "$atag_tmp/atag_build" "$repo/boot/launcher/atag_build.c"
"$atag_tmp/atag_build" "$out/atags.bin" >/dev/null

# 3. Carry the loader source alongside so staging is self-describing.
install -m 0644 "$repo/boot/launcher/qnx_loader.c" "$out/qnx_loader.c.ref"

printf 'launcher pieces in %s:\n' "$out"
ls -l "$out/handoff_head.bin" "$out/atags.bin" "$out/qnx_loader.c.ref"
printf 'stub: %s bytes  atags: %s bytes\n' \
    "$(stat -c %s "$out/handoff_head.bin")" "$(stat -c %s "$out/atags.bin")"
