#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Offline check: do the TrustZone-watchdog programs in a BB10 boot image (startup.ifs)
# match the bb2droid Classic 10.3.3.3216 profile? Reads files only; never touches a handset.
# Usage: check-bb2droid-tz-profile.sh <startup.ifs> [ifs-inventory binary]
set -euo pipefail
IFS_PATH=${1:?usage: $0 <startup.ifs> [rainier-ifs-inventory binary]}
INV=${2:-artifacts/firmware-2639/ifs-inventory/target/release/rainier-ifs-inventory}
# Values from bb2droid devices/classic/bb10/tzwdt-firmware-profile.h at d82253ba
declare -A WANT_SIZE=([bide-msm8x60]=99874 [trustzone-msm8x60]=49980)
declare -A WANT_SHA=(
  [bide-msm8x60]=3e5cf92eec8fda522597a9c5d378072477019713ce2d3f5064d5b7e512e89c50
  [trustzone-msm8x60]=b36192c3579384192b99585d362df4ed02bacc86080d486a6eaf8b5f62b8db4e)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
rc=0
for name in bide-msm8x60 trustzone-msm8x60; do
  "$INV" "$IFS_PATH" "proc/boot/$name" > "$tmp/$name"
  size=$(stat -c%s "$tmp/$name"); sha=$(sha256sum "$tmp/$name" | cut -c1-64)
  if [[ $size == "${WANT_SIZE[$name]}" && $sha == "${WANT_SHA[$name]}" ]]; then
    echo "MATCH     $name size=$size sha256=$sha"
  else
    echo "MISMATCH  $name size=$size sha256=$sha (Classic 3216: size=${WANT_SIZE[$name]})"; rc=1
  fi
done
exit $rc
