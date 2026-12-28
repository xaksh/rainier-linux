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

One command builds everything from this repository alone:

```bash
bash scripts/build-sysadmin-kernel.sh   # about 10 min the first time on 16 cores, a minute or two after that
bash scripts/pack-q5-bundle.sh
```

1. **`scripts/prepare-kernel-tree.sh`** (called by the build) downloads Linux 7.3.8, checks its SHA-256, unpacks it to `~/.cache/rainier-linux/linux-7.3.8-rainier` and applies `kernel/patches/series-7.3.8/` with zero fuzz. When the series changes it makes the tree again; never edit that tree by hand, edit the repository.
2. **`kernel/patches/series-7.3.8/`** holds every change to mainline files, in the order of its `series` file: Kconfig/Makefile entries, PMIC, clocks, SDIO, SMP, keypad. The older `kernel/patches/0001..0015` are kept as history only; they do not apply to a clean tree.
3. **Rainier's own files** are copied from `kernel/` on every build: the Device Tree (`qcom-msm8960-blackberry-rainier.dts`), SMP, watchdogs, display, GPU, audio, SLIMbus, `rainier_l2_scale.c` and `rainier_sclk.c`.
4. **Kernel config fragment (`kernel/config/rainier-sysadmin.fragment`):**
   - Enables `CONFIG_SMP`, `CONFIG_PSTORE_RAM`, `CONFIG_PSTORE_CONSOLE`, `CONFIG_SOFTLOCKUP_DETECTOR`, `CONFIG_DETECT_HUNG_TASK`, `CONFIG_BRCMFMAC_SDIO`, `CONFIG_USB_CONFIGFS_NCM`, `CONFIG_I2C_QUP`, `CONFIG_BATTERY_MAX17042`, `CONFIG_FB_SIMPLE`/`rainier_fb`.

### Incremental Rebuild & Bundle Pack

Edit the files in `kernel/` and run the same two commands again; only what changed is compiled. The output directory is `~/.cache/rainier-linux/rainier-kernel-7.3.8`, the results go to `artifacts/rainier-sysadmin/`.

`scripts/pack-q5-bundle.sh` generates:
- `atags.bin` (`0x90000100`) with Q5's verified RAM banks (`0x2f100000@0x90000000`, `0x40000000@0xc0000000`) and the kernel command line: the `CMDLINE` line of the script (audio needs `rainier.audio=apr rainier.slimbus=ctrl`).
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

## Release files

`scripts/build-release.sh` makes everything that is published, from a copy of the repository on a
neutral path. Its head lists what it needs. A normal build has your user and computer name in the
kernel, and `scripts/build-debian-rootfs.sh` puts your own SSH keys and BB10's Wi-Fi files into the
image: never publish those.

```bash
export XDG_CACHE_HOME=/var/tmp/rainier-release/cache
for step in kernel app system pack; do bash scripts/build-release.sh $step v0.1; done
python3 scripts/check-release.py words.txt /var/tmp/rainier-release/out/*.zip
```

VERIFIED for v0.1 (2026-12-28): the card image in QEMU (`vexpress-a9`): it grows to the card, takes
`wifi.txt` and `authorized_keys`, and lets nobody in without a key. On the Q5 the same system ran from
an image file on the card, with the same kernel source: both desktops, Wi-Fi, SSH, apt, both cameras;
sound and Bluetooth start. Not tested: a blank card written with the image and started in the phone.

`words.txt` is a list of your own, one per line: names, addresses, networks, serial numbers. Keep it
out of Git. The check opens the zips, the app, the card image and the kernel, and also looks for keys,
home folders and BB10's files.
