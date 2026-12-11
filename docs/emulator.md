# ARMv7 build and serial test

**M4 complete.** The VExpress-A9 build meets the minimal ARMv7 Linux acceptance criteria. On 2026-12-07, all eight checksums verified in both builds, their checksum manifests matched, and both archived serial logs showed Linux 6.12.27 executing the BusyBox shell smoke test.

The test target is QEMU's Versatile Express A9 board with a PL011 serial console, 256 MiB of guest RAM and a RAM-backed root filesystem. The test starts a full Linux kernel, waits for BusyBox init to start a login prompt, logs in and runs a command in the guest shell. The guest must report `armv7l`, read `/proc/cpuinfo`, find `/sys/class/tty` and run BusyBox. A fresh random marker distinguishes a command result from serial echo. The source configuration lives under `rootfs/buildroot/`. Rainier board configuration belongs under `kernel/` when physical evidence supports it. [QEMU machine documentation](https://www.qemu.org/docs/master/system/arm/vexpress.html)

## Using the build

In the `rainier-linux` directory on x86-64 Ubuntu 24.04, run the following commands. From PowerShell in that same directory, prefix each command with `wsl -d Ubuntu-24.04 --`.

```sh
make setup
make kernel rootfs
make test
make qemu
```

`make setup` installs the locked Ubuntu packages if needed and extracts a checksum-verified Ghidra release into the user's project cache. The first build needs network access. The build script checks the Buildroot Git revision, and Buildroot verifies dependency archives against its pinned hashes. It compiles Linux and BusyBox using Bootlin's ARMv7 hard-float musl toolchain. Both image targets share a single Buildroot configuration and dependency graph. In the interactive emulator, log in as `root` with an empty password. Run `poweroff -f` to exit.

Buildroot uses a cache on the Ubuntu filesystem, normally `~/.cache/rainier-linux/`. The path must be free of whitespace. Setting `XDG_CACHE_HOME` to a new absolute path on that filesystem selects a clean build. The Windows checkout can contain spaces. Host and source pins are in `rootfs/buildroot/ubuntu-packages.lock` and `rootfs/buildroot/sources.env`. Recreating an older Ubuntu package selection may require the Ubuntu archive snapshot from the build date. [Ubuntu snapshot instructions](https://snapshot.ubuntu.com/)

The host's WSL resolver initially failed to resolve `toolchains.bootlin.com`. The archive was fetched from Bootlin over HTTPS using a separately resolved address, checked against the pinned SHA-256 and placed in the Buildroot download cache. If a clean build encounters the same DNS failure, obtain `armv7-eabihf--musl--stable-2024.05-1.tar.xz` from Bootlin, check the digest below and place the file under `<cache>/downloads/toolchain-external-bootlin/`. Buildroot also checks the archive on use. [Bootlin archive catalogue](https://toolchains.bootlin.com/releases_armv7-eabihf.html)

## Source inputs

| Input | Pin | Source and licence |
| --- | --- | --- |
| Buildroot | 2025.02.9, commit `a6758069c24166b757580af1ea30d3304d9fd5d1` | Project build system, GPL-2.0-or-later with separately licensed components. [Release tree](https://gitlab.com/buildroot.org/buildroot/-/tree/a6758069c24166b757580af1ea30d3304d9fd5d1) |
| Linux | 6.12.27, source SHA-256 `8f4655a4cc7f93d72f515bbca54756de26ddaf5949790da6a17f766e3c33dc79` | Generic vexpress board configuration, GPL-2.0-only. [Pinned input digest](https://gitlab.com/buildroot.org/buildroot/-/blob/a6758069c24166b757580af1ea30d3304d9fd5d1/board/qemu/patches/linux/linux.hash) |
| BusyBox | 1.37.0, source SHA-256 `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4` | BusyBox init, shell and utilities, GPLv2 with per-file notices. [Pinned package recipe](https://gitlab.com/buildroot.org/buildroot/-/blob/a6758069c24166b757580af1ea30d3304d9fd5d1/package/busybox/busybox.mk) |
| Bootlin | armv7-eabihf musl stable 2024.05-1, SHA-256 `5b34157a4c9f53064002f12f57c42836cd551c591a4be6a99b3ee201add506aa` | Prebuilt Linux-hosted cross toolchain. Component licences include GCC's GPL with runtime exception and musl's MIT licence. [Release catalogue](https://toolchains.bootlin.com/releases_armv7-eabihf.html) |
| QEMU | Ubuntu package `1:8.2.2+ds-0ubuntu1.20` | System emulator with TCG, GPLv2 with per-file licences. [Machine model](https://www.qemu.org/docs/master/system/arm/vexpress.html) |
| Ghidra | 11.4.2, official release SHA-256 in sources.env | Offline analysis tool, Apache-2.0 with additional component licences. [Release and digest](https://github.com/NationalSecurityAgency/ghidra/releases/tag/Ghidra_11.4.2_build) |
| Radare2 | Ubuntu package `5.5.0+dfsg-1.1ubuntu3` | Offline binary inspection, LGPLv3 with per-file licences. [Project](https://github.com/radareorg/radare2) |

## Outputs

The build publishes `zImage`, `vexpress-v2p-ca9.dtb`, `rootfs.cpio.gz`, resolved kernel and Buildroot configurations, dependency metadata, the post-build hook and `SHA256SUMS` under `artifacts/qemu/`. The exported Buildroot configuration uses repository-relative paths for the project defconfig and hook. The original config remains in the build cache. The launch script verifies the checksums before each boot. The automated test records the serial transcript in `serial.log`. `make clean` removes the exported images and metadata. The Linux-side build cache remains available for incremental builds.

## Verification on 2026-12-06

On Ubuntu 24.04.4 under WSL, `make setup` completed with all 36 locked Ubuntu package versions present. `make test` built the kernel and initramfs, passed all five host utility tests, and booted Linux 6.12.27 to an ARMv7 BusyBox serial login in QEMU 8.2.2. The guest shell read procfs, found sysfs and invoked BusyBox. The kernel banner reported GCC 13.3.0 and GNU binutils 2.41.

A second build used a separate checkout, source tree and output directory on the same Ubuntu installation. It reused verified download archives. The two independently compiled kernels and device trees matched. The initial initramfs difference came from one unused libstdc++ GDB auto-load helper, which embedded the build directory. The resolved Buildroot configurations also contained different absolute defconfig paths. After removing the helper during packaging and normalizing the exported configuration paths, both output directories passed `make test` and all eight published SHA-256 digests matched. Reproducibility across separate Ubuntu installations remains unmeasured.

## Rainier kernel profile

The Rainier profile runs the actual Rainier kernel configuration in emulation. It builds upstream Linux 7.3.8 from the pinned tarball in `kernel/sources.env`, using `qcom_defconfig` plus [`kernel/config/rainier-qemu.fragment`](../kernel/config/rainier-qemu.fragment). The fragment enables the MSM8960 pin control, clock, GSBI and UARTDM drivers that the [R094 description](../kernel/qcom-msm8960-rainier-r094.dts) needs, turns on highmem for 2 GiB of RAM, and adds QEMU `virt` board support for emulation only. The build also compiles the R094 DTB out of tree against the pinned SoC description, and a probe initramfs whose only program is [`boot/probe/rainier-probe.c`](../boot/probe/rainier-probe.c). It uses the locked `gcc-arm-linux-gnueabihf` cross compiler and never contacts a handset.

```sh
make rainier-kernel
make test-rainier
make qemu-rainier
```

QEMU has no MSM8960 model. The closest available shape is the `virt` machine with two Cortex-A15 cores and 2 GiB of RAM, booted with QEMU's own device tree and PL011 console. `make test-rainier` runs the host unit tests, including the R094 DTB checks, then boots the kernel and requires both CPUs online, a MemTotal of about 2 GiB with highmem in use, the `msm_serial`, `gsbi`, `msm8960-pinctrl` and `gcc-msm8960` drivers registered, and a fresh marker echoed by the probe. The MSM drivers register but do not probe, because the emulated machine has none of their hardware. Outputs, checksums and `serial.log` go to `artifacts/rainier/`.

The test does not show that the kernel runs on the Q5. It shows that the Rainier configuration builds, boots on an SMP ARMv7 machine with the handset's RAM size, and carries the drivers the board description depends on.

### Verification on 2026-12-08

In an Ubuntu 24.04 container with QEMU `1:8.2.2+ds-0ubuntu1.20` and Ubuntu's GCC 13.3.0 ARM cross compiler, the Linux 7.3.8 kernel built without warnings and booted to the probe in about 2 seconds. Both CPUs came online, MemTotal was 2056128 kB with 1310720 kB of highmem, and all four MSM8960 drivers were registered. The kernel source came from the `v7.3.8` stable Git tag, because the container could not reach kernel.org. A run of `make test-rainier` against the pinned tarball on the WSL host is still pending. The R094 DTB also passed `make CHECK_DTBS=y` with dtschema, apart from the expected missing board-specific compatible, since BlackBerry has no upstream vendor prefix.
