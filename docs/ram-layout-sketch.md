# R094 RAM layout sketch

This sketch collects what offline evidence says about where RAM sits on the SQR100-3 (R094 Rev 14). It is a planning aid for the future memory node, not a memory map. Nothing here enters the [R094 device tree](../kernel/qcom-msm8960-rainier-r094.dts) until a board-specific record confirms it. Confidence labels follow AGENTS.md. [Memory evidence ledger](memory-map.md)

## Intervals

| Physical interval (exclusive end) | Owner or use | Confidence | Source |
| --- | --- | --- | --- |
| `0x8029ca44`–`0x81c35228` | Factory QNX image (startup plus image filesystem) as placed by the stock boot path | VERIFIED as the image's requested placement. INFERRED to be DRAM on R094, because this image boots on the handset. | Startup header of the matching 10.3.2.2639 startup region (SHA-256 `2262793…483c76`): `image_paddr` = `ram_paddr` = `0x8029ca44`, `ram_size` = `0x19987e4`, `preboot_size` = `0xca44`. |
| `0x80290000` | Start of the factory image including its preboot area (`image_paddr − preboot_size`) | VERIFIED arithmetic on the same header | Same header |
| `0x80000000`–`0x80200000` | Shared memory with the modem and RPM processors | HYPOTHESIS for R094. The factory image starting above `0x80200000` is consistent with it. | Downstream MSM8960 `MSM_SHARED_RAM_PHYS 0x80000000` ([board-8960.c line 1330](https://github.com/LineageOS/android_kernel_sony_msm8x60/blob/e52cfeafb72d86941552af50afeb21407fb96778/arch/arm/mach-msm/board-8960.c#L1330)) and kernel load address `0x80208000` ([Makefile.boot line 40](https://github.com/LineageOS/android_kernel_sony_msm8x60/blob/e52cfeafb72d86941552af50afeb21407fb96778/arch/arm/mach-msm/Makefile.boot#L40)) |
| `0x80000000`–`0x100000000` | Whole DRAM window if the 2 GB are one contiguous region starting at the EBI1 base | HYPOTHESIS | BlackBerry's 2 GB specification ([hardware.md](hardware.md)) and the upstream MSM8960 placeholder `memory@80000000` with size 0, which the bootloader fills in ([7.3.8 DTSI](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/arch/arm/boot/dts/qcom/qcom-msm8960.dtsi)) |
| `0x8da00000`–`0x8f200000` | DSP RAM on the downstream reference board | Reference board only. No R094 evidence. | `DSP_RAM_BASE_8960`/`DSP_RAM_SIZE_8960` in the same downstream file |
| Below `0xa0000000` | Downstream fixed firmware and ION area, size set by build options | Reference board only. No R094 evidence. | `MSM8960_FIXED_AREA_START` in the same downstream file |

The modem, Q6 and other firmware carve-outs on R094 are UNKNOWN. BB10 registers them at run time through the reservation helper described in [memory-map.md](memory-map.md).

## How factory startup finds the banks

One bank-discovery routine reached from the dispatcher (absolute `0x802a8a9c`, startup-region offset `49240`) was decoded in this pass. It reads four region slots from a hardware register block at physical `0x00a40000`. For each slot `n` from 0 to 3, it reads:

* an enable register at `0x00a40030 + 4n`, and uses the slot only when bit 15 is set
* a mask register at `0x00a40040 + 4n`, from which bits 15:8 give the size as `2^32 − (mask << 24)`, in 16 MiB units
* a base register at `0x00a40020 + 4n`, shifted left by 16, in 64 KiB units

It then merges adjacent slots and passes each bank to the registration routine at offset `48372`. This confirms that the bank layout is read from the memory controller at boot, so no static constant in the image gives the R094 values. The dispatcher at offset `48644` selects this routine for configuration value `0x6b0`. Values `0x7b0`, `0x7b8` and `0x7bc` select a different routine at offset `50012`, and `0x720`, `0x890`, `0x8a0` and `0x7e0` select two more. Which value R094 returns is UNKNOWN.

## What this means for Linux

* Keep the memory node out of the R094 DTS. When a handoff exists, follow the upstream convention of a placeholder that the loader fills in, then add `reserved-memory` entries for each confirmed carve-out.
* Plan for the kernel image above `0x80200000`, clear of the hypothesised shared-memory region.
* 2 GiB on a 32-bit kernel without LPAE needs `CONFIG_HIGHMEM`. The Rainier QEMU profile boots with 2 GiB to exercise that path. [Emulation harness](emulator.md#rainier-kernel-profile)

## Evidence that would settle it

1. A system-page memory record (`asinfo`) from an account allowed to read it, as described in [memory-map.md](memory-map.md).
2. The register values of the four slots above, from any authorized read-only source.
3. Identification of which dispatcher value R094 returns, by tracing the runtime configuration lookup at `0x8029ec3c` offline.
