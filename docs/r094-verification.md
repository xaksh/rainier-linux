# R094 verification and open evidence

This record reconciles the recorded handset measurements with the kernel artifacts and toolchain visible in the shared workspace. It covers the SQR100-3 Rainier HSPA, R094 Rev 14, running BB10 10.3.2.2639 build 857461 with radio 10.3.2.2640. [Hardware manifest](hardware.md), [firmware inventory](../research/blackberry/firmware-2639.md)

## Measured RAM and proposed Linux ranges

The earlier stock developer account could open a shell and was denied the system-page query. The later operator-authorized capture contains eight `sysram` rows and supersedes that result for memory measurement. The raw capture stays under the ignored `captures/q5-root-2026-12-08/` directory. The captured `pidin-syspage-asinfo.txt` SHA-256 is `bb0e239b680bd84f2b196234ed704319ce10e5c20fe7c7ca850fa1d16466dc59`. [Capture notes](q5-root-findings.md), [startup and diagnostic history](memory-map.md)

QNX prints inclusive ends. The table uses exclusive ends for direct comparison with device-tree start/size pairs.

| Entry | Start | Exclusive end | Size | Interpretation |
| --- | ---: | ---: | ---: | --- |
| Measured large lower `sysram` interval | `0x8fe00000` | `0xbf1f6000` | 755.96 MiB | Live Q5 row `04a0` |
| Proposed lower Linux interval | `0x90000000` | `0xbf100000` | 753 MiB | Wholly contained in the measured lower interval. Matches the Classic selection. |
| Measured upper `sysram` interval and proposed upper Linux interval | `0xc0000000` | `0x100000000` | 1024 MiB | Live Q5 row `04c0`. Matches the Classic selection exactly. |

The other six `sysram` entries are outside the two proposed ranges. The capture establishes the allocation reported by BB10 on this boot. Survival of the proposed ranges across an independently supported Linux boot and the treatment of firmware-owned regions are separate hardware checks.

## Artifact and toolchain identity

| Item | Independently checked result |
| --- | --- |
| Linux kernel | WSL cache `~/.cache/rainier-linux/rainier-kernel-7.3.8-5e739031e7ba51a0/arch/arm/boot/zImage` is a little-endian ARM `zImage`, release 7.3.8, SHA-256 `a6aef3af4328a5a02af598dc5bd45c2358c3a8c9ba1392ae48900d4fc74cdeca`. Its config enables `ARCH_QCOM`, `ARCH_VIRT`, `HIGHMEM` and the MSM serial console. |
| Cached reference DTB | `qcom-msm8960-rainier-r094.dtb` in the same cache has SHA-256 `e3a0eada6b70cf4fc3de5f7184c968403d2907065685d5f1d90654f264429f75`. `fdtget` confirms the R094 model, GSBI9 UART disabled, both inherited MMC controllers disabled and no root memory node. This is the reference DTB. |
| Device build and staging | The workspace has a separate boot DTS and device fragments. The documented `artifacts/rainier-device/` staging directory was absent here, and `artifacts/rainier/` was empty. A complete device-specific kernel, DTB and initramfs manifest remains to be checked against the source in this workspace. |
| Docker toolchain | WSL Docker resolves `ghcr.io/xiazy/blackberry10-toolchain:latest` as `linux/amd64` with repo digest `sha256:60ce49510a37ed92368cca010bbaabf97b12d209b9fab179e8491b266bb2578f`. The unqualified `blackberry10-toolchain:latest` tag did not resolve. This check verified the image identity only. |
| Factory firmware candidate | The supplied archive contains OS 10.3.2.2639 build 857461 and radio 10.3.2.2640, with SQR100-3 and Rainier HSPA markers. The inventory has file and component hashes. Factory provenance and restoration on this Q5 remain unverified. |

The original VExpress-A9 BusyBox smoke test and the newer Rainier QEMU reports cover host-side behavior. Physical GSBI9, PMIC and storage validation require evidence from R094 hardware. [Emulator results](emulator.md), [reference DTS](../kernel/qcom-msm8960-rainier-r094.dts), [recovery status](recovery.md)

## Evidence still needed

| Area | Existing evidence | What remains to verify |
| --- | --- | --- |
| Console | Stock configuration identifies GSBI9. The capture notes report serial settings and a clock value decoded from stock files. | Verify the physical output path and capture a Linux early-console marker on R094. |
| eMMC and microSD | The cached reference DTB keeps both controllers disabled. BB10 exposes microSD in its normal storage mode. | Identify the removable slot's controller, card-detect wiring and supplies, and independently check that a device candidate leaves internal storage inaccessible. |
| Regulators and power | The decoded firmware and live findings name board supplies. | Confirm relevant voltage and enable states on R094. Charging and thermal behavior under Linux remain unverified. |
| Boot memory exclusions | The `asinfo` report describes the allocations BB10 published. | Confirm the final device description leaves firmware-owned areas outside Linux's usable memory. A live RAM report establishes neither temporary boot allocations nor their lifetime. |
| Boot evidence | The workspace contains a compiled Linux 7.3.8 kernel and recorded emulation results. | Identify the exact device artifact set and its checksums. A supported Q5 kernel start, early kernel log and independent userspace marker remain unverified. |
| Return to stock | A version-matched factory candidate is on disk. | Verify provenance and model compatibility and validate restoration separately. |

No live diagnostic, build, container run or handset boot was performed for this documentation pass. The existing captures and artifacts were read locally.
