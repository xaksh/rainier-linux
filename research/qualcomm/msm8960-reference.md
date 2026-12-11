# Upstream MSM8960 reference build

On 2026-12-06, an unmodified Linux 6.12.27 source tree built with the upstream `qcom_defconfig` and Bootlin GCC 13.3.0. The source tarball matched the digest pinned by the Buildroot recipe. The build produced an ARM kernel and the two MSM8960 board DTBs in this release. All four exported SHA-256 checks passed. This was a host-side compile and DTB inspection. The Q5 board needs its own evidence-backed description. [Pinned inputs](../../docs/emulator.md#source-inputs)

## What the compiled device trees describe

| Property | Qualcomm CDP | Samsung Express ATT |
| --- | --- | --- |
| Root compatible, most specific first | `qcom,msm8960-cdp` | `samsung,expressatt` |
| Shared SoC compatible | `qcom,msm8960` | `qcom,msm8960` |
| Default console | `serial0:115200n8` | `serial0:115200n8` |
| Interrupt and timer bindings | MSM QGIC2 and KPSS timer | MSM QGIC2 and KPSS timer |
| Enabled storage controllers | Two PL18x controllers | Two PL18x controllers |
| ChipIdea USB controller | Disabled | Enabled in OTG mode |

The reference boards use board-specific regulator connections and enable different peripherals even with the same SoC description. A Rainier DTS needs its own console wiring, storage power and card-detection information, USB role and power configuration, and peripheral identifiers. [Linux 6.12 stable Qualcomm device-tree directory](https://sources.debian.org/src/linux/6.12.107-1/arch/arm/boot/dts/qcom)

The resolved config includes the MSM UART console, PrimeCell MMC, ChipIdea USB, and Qualcomm high-speed USB PHY. MSM DRM was configured as a module, including MDP4 and the MSM8960 DSI PHY. This build produced `zImage` and DTBs. The DRM module was outside the build targets.

## Graphics driver version matters

Linux 6.12.27 contains the A2xx backend with catalog revisions 200, 201 and 220. Linux LTS 6.12.121 and 6.18.67 list those same revisions. The A225.6 entry merged for Linux 7.0 and is present in stable 7.3.8. It covers **MSM8960v3**, the family reported by the attached Q5, and documents a different firmware requirement for v2. The Linux firmware project lists the files expected by the newer catalog. Display scanout and GPU acceleration have separate requirements. [Live stock BB10 capture](../blackberry/bb10-discovery-2026-12-06.json), [Linux 6.12.121 catalog](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v6.12.121/drivers/gpu/drm/msm/adreno/a2xx_catalog.c), [Linux 6.18.67 catalog](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v6.18.67/drivers/gpu/drm/msm/adreno/a2xx_catalog.c), [Linux 7.3.8 catalog](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/drivers/gpu/drm/msm/adreno/a2xx_catalog.c), [Linux firmware inventory](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/+/refs/tags/20250509/WHENCE)

The 7.4-rc5 SoC tree also adds a Resource Power Manager clock input for the MSM8960 USB controller beyond the clocks in 7.3.8. This favors reviewing recent USB changes before expecting an older reference build to provide gadget networking. [Linux 7.3.8 SoC tree](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/arch/arm/boot/dts/qcom/qcom-msm8960.dtsi), [Linux 7.4-rc5 SoC tree](https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux/+/refs/tags/v7.4-rc5/arch/arm/boot/dts/qcom/qcom-msm8960.dtsi)

The 7.3.8 builds on 2026-12-06 produced the two reference DTBs, the A2xx catalog object with references to `a225_pm4.fw` and `a225_pfp.fw`, and a complete little-endian ARM `zImage` using Bootlin GCC 13.3.0 and GNU ld 2.41. Both DTBs retained their expected root compatible strings. The archive matched kernel.org's SHA-256 `92e118f37ec9971bb20f91144cc5907fac4af7899f60109681ce2462e0e22eec`. All five exported checksums passed, including the final kernel config and `qcom-reference-zImage` at `5b125447a1c1bdd0b97894321110276e9389c5edb22cdbf5b18187c2a1486683`. The first full build used the host build timestamp. The completed DRM module, an independent deterministic 7.3.8 rebuild and runtime on a physical board remain unverified. [Kernel.org checksums](https://cdn.kernel.org/pub/linux/kernel/v7.x/sha256sums.asc), [M3 decision](../../docs/decisions/0002-rainier-kernel-baseline.md)

## Reproduce the host-side build

Use the checksum-verified Linux 6.12.27 archive from the project build cache, an empty output directory and the project toolchain's `arm-linux-` prefix. Set `source`, `output` and `cross` to absolute Linux paths.

```sh
export KBUILD_BUILD_USER=rainier
export KBUILD_BUILD_HOST=reference
export KBUILD_BUILD_TIMESTAMP='2025-12-11 08:20:34 UTC'
make -C "$source" O="$output" ARCH=arm CROSS_COMPILE="$cross" qcom_defconfig
make -C "$source" O="$output" ARCH=arm CROSS_COMPILE="$cross" -j12 \
  zImage qcom/qcom-msm8960-cdp.dtb qcom/qcom-msm8960-samsung-expressatt.dtb
```

Repeat with the checksum-verified 7.3.8 archive in separate source and output directories for the newer build. Add `drivers/gpu/drm/msm/adreno/a2xx_catalog.o` to the make targets. To match the timestamp in the published 7.3.8 image, use `KBUILD_BUILD_TIMESTAMP='Sun Dec  6 23:51:18 AWST 2026'` and `KBUILD_BUILD_VERSION=1`.

Published reference outputs reside under the ignored `artifacts/msm8960-reference/` and `artifacts/msm8960-reference-7.3.8/` directories. Use `sha256sum --check SHA256SUMS` in each directory to verify them.
