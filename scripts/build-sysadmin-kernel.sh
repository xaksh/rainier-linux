#!/usr/bin/env bash
# Build Q5 (R094) Mainline Linux 7.3.8 Sysadmin Controller kernel, modules, and DTB.
# Host-only: never contacts or modifies a handset.
set -euo pipefail
export PATH=/usr/local/bin:/usr/bin:/bin LC_ALL=C TZ=UTC

REPO=$(cd "$(dirname "$0")/.." && pwd)
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/rainier-linux"
SRC="$CACHE/linux-7.3.8"
OUT="$CACHE/rainier-kernel-sysadmin-7.3.8"
IMAGES="$REPO/artifacts/rainier-sysadmin"
mkdir -p "$OUT" "$IMAGES"

# Apply out-of-tree patches idempotently (0001 AP WDT, 0002 PM8922 TFT WDT)
if ! grep -q "RAINIER_WDT_TAKEOVER" "$SRC/arch/arm/mach-qcom/Kconfig"; then
    echo "applying patch: 0001-rainier-ap-watchdog-takeover.patch"
    (cd "$SRC" && patch -p1 -N -s < "$REPO/kernel/patches/0001-rainier-ap-watchdog-takeover.patch")
else
    echo "patch already applied: 0001-rainier-ap-watchdog-takeover.patch"
fi
if ! grep -q "RAINIER_TFT_WDT" "$SRC/arch/arm/mach-qcom/Kconfig"; then
    echo "applying patch: 0002-rainier-pm8922-tft-watchdog.patch"
    (cd "$SRC" && patch -p1 -N -s < "$REPO/kernel/patches/0002-rainier-pm8922-tft-watchdog.patch")
else
    echo "patch already applied: 0002-rainier-pm8922-tft-watchdog.patch"
fi

# 0006 v2: Krait WFI fixup (CPMR bit 17 around WFI) + default-off SAW2 retention.
# Boot #32's v1 is reversed first if the cached tree still carries it.
if grep -q "spm_enter_ret_state" "$SRC/drivers/cpuidle/cpuidle-qcom-spm.c" && \
   ! grep -q "rainier_krait_wfi" "$SRC/drivers/cpuidle/cpuidle-qcom-spm.c"; then
    echo "reversing patch: archive/0006-v1-boot32-retention-cpuidle.patch"
    (cd "$SRC" && patch -p1 -R -s < "$REPO/kernel/patches/archive/0006-v1-boot32-retention-cpuidle.patch")
fi
if ! grep -q "rainier_krait_wfi" "$SRC/drivers/cpuidle/cpuidle-qcom-spm.c"; then
    echo "applying patch: 0006-rainier-qcom-spm-retention-cpuidle.patch"
    (cd "$SRC" && patch -p1 -N -s < "$REPO/kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch")
else
    echo "patch already applied: 0006-rainier-qcom-spm-retention-cpuidle.patch"
fi

if ! grep -q "RAINIER_L2_SCALE" "$SRC/arch/arm/mach-qcom/Kconfig"; then
    echo "applying patch: 0007-rainier-krait-l2-scaling.patch"
    (cd "$SRC" && tr -d '\r' < "$REPO/kernel/patches/0007-rainier-krait-l2-scaling.patch" | patch -p1 -N -s)
else
    echo "patch already applied: 0007-rainier-krait-l2-scaling.patch"
fi

if ! grep -q "RAINIER_SCLK" "$SRC/arch/arm/mach-qcom/Kconfig"; then
    echo "applying patch: 0008-rainier-mpm-sclk-clocksource.patch"
    (cd "$SRC" && tr -d '\r' < "$REPO/kernel/patches/0008-rainier-mpm-sclk-clocksource.patch" | patch -p1 -N -s)
else
    echo "patch already applied: 0008-rainier-mpm-sclk-clocksource.patch"
fi

# The display driver is maintained in the repo (kernel/rainier_fb.c).
tr -d '\r' < "$REPO/kernel/rainier_fb.c" > "$CACHE/rainier_fb.c.new"
cmp -s "$CACHE/rainier_fb.c.new" "$SRC/arch/arm/mach-qcom/rainier_fb.c" || cp "$CACHE/rainier_fb.c.new" "$SRC/arch/arm/mach-qcom/rainier_fb.c"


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
    CONFIG_MFD_PM8XXX CONFIG_CRYPTO_SHA256 CONFIG_RAINIER_L2_SCALE CONFIG_RAINIER_SCLK; do
    if ! grep -E "^${sym}=" "$OUT/.config"; then
        echo "MISSING: $sym"
        missing=1
    fi
done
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
