#!/usr/bin/env bash
# Build Q5 (R094) Mainline Linux 7.3.8 Sysadmin Controller kernel, modules, and DTB.
# Host-only: never contacts or modifies a handset.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C TZ=UTC

REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
OUT="$CACHE/rainier-kernel-7.3.8"
IMAGES="$REPO/artifacts/rainier-sysadmin"
mkdir -p "$OUT" "$IMAGES"

# The source tree comes from the repository alone (pinned tarball + patch
# series + kernel/ sources); see prepare-kernel-tree.sh.
SRC=$(bash "$REPO/scripts/prepare-kernel-tree.sh" | tail -n1)

# Strip CRs (Windows checkouts) so Kconfig sees clean values.
tr -d '\r' < "$REPO/kernel/config/rainier-sysadmin.fragment" > "$CACHE/merge-sysadmin.fragment"
# Embed the local SSH-rescue initramfs (Boot #29+), if it exists. Its /init
# is versioned in the repo (initramfs-ssh/init); busybox stays local.
if [[ -d "$CACHE/initramfs-ssh" ]]; then
    tr -d '\r' < "$REPO/initramfs-ssh/init" > "$CACHE/initramfs-ssh/init"
    chmod 0755 "$CACHE/initramfs-ssh/init"
    echo "CONFIG_INITRAMFS_SOURCE=\"$CACHE/initramfs-ssh\"" >> "$CACHE/merge-sysadmin.fragment"
fi
export ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-

(cd "$SRC" && scripts/kconfig/merge_config.sh -O "$OUT" -m arch/arm/configs/qcom_defconfig "$CACHE/merge-sysadmin.fragment")
make -C "$SRC" O="$OUT" -j"$(nproc)" -s olddefconfig

echo "=== VERIFYING MANDATORY CONFIGS ==="
missing=0
for sym in \
    CONFIG_QCOM_WDT CONFIG_RAINIER_WDT_TAKEOVER CONFIG_RAINIER_TFT_WDT \
    CONFIG_ARM_APPENDED_DTB CONFIG_ARM_ATAG_DTB_COMPAT \
    CONFIG_USB_CHIPIDEA CONFIG_USB_CHIPIDEA_UDC CONFIG_USB_CHIPIDEA_MSM CONFIG_PHY_QCOM_USB_HS \
    CONFIG_USB_CONFIGFS_NCM CONFIG_USB_CONFIGFS_RNDIS CONFIG_USB_CONFIGFS_ECM \
    CONFIG_MMC_ARMMMCI CONFIG_MMC_QCOM_DML \
    CONFIG_TUN CONFIG_IPV6 CONFIG_NETFILTER \
    CONFIG_CFG80211 CONFIG_BRCMFMAC CONFIG_BRCMFMAC_SDIO \
    CONFIG_KEYBOARD_PMIC8XXX \
    CONFIG_FB_SIMPLE CONFIG_DRM_FBDEV_EMULATION \
    CONFIG_PSTORE CONFIG_PSTORE_CONSOLE CONFIG_PSTORE_RAM CONFIG_PSTORE_PMSG \
    CONFIG_MFD_PM8XXX CONFIG_CRYPTO_SHA256 CONFIG_RAINIER_L2_SCALE CONFIG_RAINIER_SCLK \
    CONFIG_RAINIER_GPU CONFIG_RAINIER_AUDIO_STATE CONFIG_RAINIER_SLIMBUS \
    CONFIG_SLIMBUS CONFIG_RAINIER_SLIM_CTRL CONFIG_RAINIER_AUDIO_DSP \
    CONFIG_RAINIER_WCD9310 CONFIG_RAINIER_APR CONFIG_RTAC CONFIG_RAINIER_CARD CONFIG_KEXEC CONFIG_HOTPLUG_CPU \
    CONFIG_RAINIER_KMS CONFIG_RAINIER_CAM CONFIG_RAINIER_LED; do
    if ! grep -E "^${sym}=" "$OUT/.config"; then
        echo "MISSING: $sym"
        missing=1
    fi
done
# CONFIG_QCOM_APR must stay OFF: the mainline APRv2 module exports the same
# apr_send_pkt() name the backported M1.2c-5a-ii stack defines, and nothing
# in this config uses APRv2 (the Q5's Q6 is APRv1 over legacy SMD).
if grep -qE "^CONFIG_QCOM_APR=" "$OUT/.config"; then
    echo "ERROR: CONFIG_QCOM_APR must be off (symbol collision with the backported APR core)" >&2
    missing=1
fi
if [[ "$missing" -ne 0 ]]; then
    echo "ERROR: one or more mandatory configs missing!" >&2
    exit 1
fi

echo "=== BUILDING zImage, modules, dtc ==="
make -C "$SRC" O="$OUT" -j"$(nproc)" zImage modules scripts_dtc
rm -rf "$OUT/modroot"
make -C "$SRC" O="$OUT" INSTALL_MOD_PATH="$OUT/modroot" modules_install

echo "=== COMPILING qcom-msm8960-blackberry-rainier.dts ==="
QCOM="$SRC/arch/arm/boot/dts/qcom"
"${CROSS_COMPILE}cpp" -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
    -I "$REPO/kernel" -I "$QCOM" -I "$SRC/include" -I "$SRC/scripts/dtc/include-prefixes" \
    -o "$OUT/qcom-msm8960-blackberry-rainier.dts.pp" \
    "$REPO/kernel/qcom-msm8960-blackberry-rainier.dts"
"$OUT/scripts/dtc/dtc" -I dts -O dtb -i "$REPO/kernel" -i "$QCOM" \
    -o "$OUT/qcom-msm8960-blackberry-rainier.dtb" \
    "$OUT/qcom-msm8960-blackberry-rainier.dts.pp"

cp "$OUT/arch/arm/boot/zImage" "$OUT/zImage.pad"
truncate -s %4 "$OUT/zImage.pad"
cat "$OUT/zImage.pad" "$OUT/qcom-msm8960-blackberry-rainier.dtb" > "$OUT/zImage-dtb"

install -m 0644 "$OUT/arch/arm/boot/zImage" "$IMAGES/zImage"
install -m 0644 "$OUT/qcom-msm8960-blackberry-rainier.dtb" "$IMAGES/qcom-msm8960-blackberry-rainier.dtb"
install -m 0644 "$OUT/zImage-dtb" "$IMAGES/zImage-dtb"
install -m 0644 "$OUT/.config" "$IMAGES/linux.config"
(cd "$IMAGES" && sha256sum zImage qcom-msm8960-blackberry-rainier.dtb zImage-dtb linux.config > SHA256SUMS)
echo "=== DONE ==="
ls -lh "$IMAGES"
