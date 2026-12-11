# Building Rainier-Linux (Kernel, Bundle & Debian Rootfs)

All builds run on **x86-64 Ubuntu 24.04** (native or WSL2). Nothing in the build pipeline touches the handset.

---

## 1. Prerequisites (Ubuntu 24.04 / WSL2)

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential bc bison flex libssl-dev libelf-dev \
  gcc-arm-linux-gnueabihf binutils-arm-linux-gnueabihf \
  device-tree-compiler u-boot-tools lzop xz-utils cpio \
  python3 debootstrap qemu-user-static dosfstools e2fsprogs
```

---

## 2. Mainline Linux 7.3.8 Kernel + Q5 Drivers

1. **Fetch Linux 7.3.8** (cached outside the repo, e.g. `~/.cache/rainier-linux/linux-7.3.8`):
   ```bash
   bash scripts/build-sysadmin-kernel.sh
   ```
2. **Rainier board files copied into `arch/arm/mach-qcom/` & `arch/arm/boot/dts/qcom/`:**
   - `kernel/qcom-msm8960-blackberry-rainier.dts` — Q5 `SQR100-3` Device Tree (`&sdcc1` hard-disabled, `SDCC3` microSD, `SDCC4` 48 MHz Wi-Fi, `pm8921_keypad`, `rainier_fb`, `ramoops`, `gsbi3` MAX17047 battery).
   - `kernel/rainier_smp.c`, `rainier_smp.h`, `rainier_headsmp.S` — Dual-core `CPU1` release from `handoff-loader`'s park stub (`qcom,rainier-park-smp`).
   - `kernel/rainier_tzwdt.c`, `rainier_tz_proto.h`, `rainier_tz_smc.S` — TrustZone watchdog petter (every 240 s on CPU0).
   - `kernel/rainier_tft.c`, `kernel/rainier_wdt.c` — PM8922 TFT watchdog (`rainier.tft=off`) & KPSS AP watchdog helpers.
   - `kernel/rainier_fb.c`, `kernel/rainier_fb_panel.h` — MDP4 + DSI1 720×720 60 Hz display takeover.
3. **Required mainline patches (`kernel/patches/`):**
   - `0002-rainier-pm8922-tft-watchdog.patch` — PM8922 TFT WDT support.
   - `0003-rainier-pm8xxx-mask-unclaimed-bb10-irqs.patch` — **Critical:** masks & clears unclaimed BB10-inherited PM8922 IRQs so CPU 0 never livelocks in an IRQ storm after ~35–55 minutes.
   - `pmic8xxx-keypad.c` — preserves BB10's inherited `KEYP_CTRL`/`KEYP_SCAN` registers on probe so keys never stick.
4. **Kernel config fragment (`kernel/config/rainier-sysadmin.fragment`):**
   - Enables `CONFIG_SMP`, `CONFIG_PSTORE_RAM`, `CONFIG_PSTORE_CONSOLE`, `CONFIG_SOFTLOCKUP_DETECTOR`, `CONFIG_DETECT_HUNG_TASK`, `CONFIG_BRCMFMAC_SDIO`, `CONFIG_USB_CONFIGFS_NCM`, `CONFIG_I2C_QUP`, `CONFIG_BATTERY_MAX17042`, `CONFIG_FB_SIMPLE`/`rainier_fb`.

### Incremental Rebuild & Bundle Pack

After editing DTS or drivers, rebuild `zImage-dtb` and pack `rainier-boot.bundle`:

```bash
KSRC="$HOME/.cache/rainier-linux/linux-7.3.8"
KOUT="$HOME/.cache/rainier-linux/rainier-kernel-sysadmin-7.3.8"

cp kernel/qcom-msm8960-blackberry-rainier.dts "$KSRC/arch/arm/boot/dts/qcom/"
make -C "$KSRC" O="$KOUT" ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- -j"$(nproc)" \
  zImage qcom/qcom-msm8960-blackberry-rainier.dtb

cat "$KOUT/arch/arm/boot/zImage" \
    "$KOUT/arch/arm/boot/dts/qcom/qcom-msm8960-blackberry-rainier.dtb" \
    > artifacts/rainier-sysadmin/zImage-dtb

bash scripts/pack-q5-bundle.sh
```

`scripts/pack-q5-bundle.sh` generates:
- `atags.bin` (`0x90000100`) with Q5's verified RAM banks (`0x2f100000@0x90000000`, `0x40000000@0xc0000000`) and kernel cmdline:
  ```text
  rainier_smp=boot cpuidle.off=1 clk_ignore_unused pd_ignore_unused root=/dev/mmcblk0p2 rootwait rw rainier.tft=off q20_park=0xbff7b000 q20_fb=clk+smmu+bars+video console=tty0 brcmfmac.roamoff=1
  ```
- `rainier-boot.bundle` (`payload.bin` + `zImage-dtb` @ `0x92000000` + `atags.bin` @ `0x90000100`).

---

## 3. BB10 Handoff Tools (`handoff-loader`, `pmem-object`, `tzwdt-state`)

The BB10-side QNX ELF binaries are cross-built from upstream [`bb2droid`](https://github.com/meowingwhitey/bb2droid) using `DEVICE=rainier`:

```bash
bash scripts/build-q5-bb10-tools.sh
```

This produces `artifacts/rainier-sysadmin/bb10/`:
- `pmem-object` — reserves and inspects BB10 preserved memory (`/preservedmem`).
- `tzwdt-state` — reads `bide-msm8x60`'s live TrustZone watchdog counter & hash state.
- `handoff-loader` — parks CPU1, copies segments into RAM, disables MMU, and jumps to `zImage-dtb`.

---

## 4. Persistent Debian 13 (`trixie`, `armhf`) microSD Rootfs

Prepare an external microSD card with two partitions:
- `p1` — 256 MiB FAT32 (optional staging/firmware)
- `p2` — remaining space ext4 (`root=/dev/mmcblk0p2`)

Build and populate the Debian 13 `trixie` (`armhf`) rootfs:

```bash
bash scripts/build-debian-rootfs.sh
```

On first live boot (or chroot), install the lightweight 720×720 desktop & sysadmin stack:

```bash
apt-get update
apt-get install -y \
  xserver-xorg-core xserver-xorg-video-fbdev \
  xserver-xorg-input-evdev xserver-xorg-input-libinput \
  xinit x11-xserver-utils i3-wm i3status rofi xfce4-terminal \
  fonts-dejavu-core dbus-x11 scrot xdotool \
  tmux htop vim-tiny git curl ca-certificates nmap mtr-tiny iperf3
```

If you expand `p2` to fill a 64 GB card, run `resize2fs /dev/mmcblk0p2` live from Linux.
