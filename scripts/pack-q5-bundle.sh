#!/usr/bin/env bash
# Pack Q5 (rainier) boot bundle for handoff-loader:
#   payload.bin (v1) + zImage-dtb (@ 0x92000000) + atags.bin (@ 0x90000100)
set -euo pipefail

PMEM_BASE="${1:-0xbfefb000}"
RUN_ID="${2:-0x$(date '+%m%d%H%M')}"
REPO="$(cd "$(dirname "$0")/.." && pwd)"
BB2D="$REPO/artifacts/upstream/bb2droid"
ART="$REPO/artifacts/rainier-sysadmin"
OUT="$ART/bb10"
WORK="/tmp/q5-bundle-work"
rm -rf "$WORK" && mkdir -p "$WORK"

# consoleblank=0: prevent Linux's VT blank timer from firing .fb_blank while
# Xorg is running (q5-pwrkeyd handles explicit pocket sleep via LM3585).
CMDLINE="rainier_smp=boot clk_ignore_unused pd_ignore_unused root=/dev/mmcblk0p2 rootwait rw rainier.tft=off rainier.audio=apr rainier.slimbus=ctrl q20_park=0xbff7b000 q20_fb=clk+smmu+bars+video console=tty0 consoleblank=0 quiet loglevel=3 brcmfmac.roamoff=1"

echo "=== 1. Build ATAGs (0x90000100) ==="
# Memory banks matching Q5 R094 pidin syspage=asinfo:
#   0x90000000..0xBF0FFFFF (0x2F100000 = 753 MiB)
#   0xC0000000..0xFFFFFFFF (0x40000000 = 1024 MiB)
ZSIZE=$(stat -c%s "$ART/zImage-dtb")
DEVICE=rainier python3 -I "$BB2D/kernel/msm8960/make-atags.py" build --force \
  --mem 0x2f100000@0x90000000 \
  --mem 0x40000000@0xc0000000 \
  --cmdline "$CMDLINE" \
  --zimage "0x92000000,$ZSIZE" \
  --load-addr 0x90000100 \
  --phys-offset 0x90000000 \
  -o "$WORK/atags.bin" \
  --dump "$WORK/atags.txt"
cat "$WORK/atags.txt"

echo "=== 2. Build payload blob (preset=kernel, DEVICE=rainier) ==="
DEVICE=rainier python3 -I "$BB2D/bb10/payload/make-payload.py" build \
  --preset kernel \
  --template "$OUT/payload.bin" \
  --pmem-base "$PMEM_BASE" \
  --run-id "$RUN_ID" \
  --seg "0x92000000:$ART/zImage-dtb" \
  --seg "0x90000100:$WORK/atags.bin" \
  -o "$WORK/boot.blob"
DEVICE=rainier python3 -I "$BB2D/bb10/payload/make-payload.py" show "$WORK/boot.blob" | head -n 30

echo "=== 3. Pack boot bundle ==="
DEVICE=rainier python3 -I "$BB2D/bb10/loader/pack-bundle.py" build \
  -o "$OUT/rainier-boot.bundle" \
  "$WORK/boot.blob" "$ART/zImage-dtb" "$WORK/atags.bin"
DEVICE=rainier python3 -I "$BB2D/bb10/loader/pack-bundle.py" show "$OUT/rainier-boot.bundle"
cp "$WORK/atags.bin" "$OUT/atags.bin"
cp "$WORK/atags.txt" "$OUT/atags.txt"
ls -lh "$OUT/rainier-boot.bundle"
sha256sum "$OUT/rainier-boot.bundle"
