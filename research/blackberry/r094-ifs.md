# R094 configuration in BB10 build 857461

The stock discovery capture identifies the physical Q5 as SQR100-3 with the machine label `MSM8960_V3.2.1.1_F_R094_Rev:14`. The supplied matching firmware's QNX image names R094 as Rainier HSPA. These observations identify the board branch to inspect. [Live stock capture](bb10-discovery-2026-12-06.json), [firmware hashes and source offsets](firmware-2639.md)

## Extraction and validation

The local analysis copied the startup-bearing remainder of the OS type-8 partition to ignored `artifacts/firmware-2639/startup.ifs` for parsing. The slice begins at executable offset `9898700`, is `10036668` bytes, and hashes to `da3c96ca99527bda45570fcf323599c86f0605125a3812cfe5d08ea91574b23b`. Using `qnx-ifs` 0.2.0 with its default parsing limits, the reader consumed `10028040` bytes and enumerated 662 entries with zero omitted. Both the startup and filesystem stored checksums matched their recomputed values. These checks validate internal integrity. Factory authenticity remains a separate check. [Parser version](https://docs.rs/crate/qnx-ifs/0.2.0), [QNX image format](https://qnx.com/developers/docs/6.5.0SP1.update/com.qnx.doc.neutrino_utilities/m/mkifs.html)

## Verified firmware records and Linux implications

| Area | Decoded R094 evidence | Linux implication and remaining evidence |
| --- | --- | --- |
| Board configuration | IFS symlink `proc/boot/dalconfig-r094.so` resolves to `proc/boot/dalconfig-r092.so`, an ELF32 ARM library with SHA-256 `fd34231df078511952671014afb61b55d818a7015798d218a3b767cd32d982a5`. | Inspect this shared Rainier DAL library for board-relevant settings. The alias identifies the library used under the R094 name. Hardware differences still require R094-specific evidence. |
| Serial | `proc/boot/ifs_variables.sh` lines 156–157 define the Qualcomm MSM8x60 defaults for GSBI9 UART and a conditional transmit-only USB-ID console. `proc/boot/start_serial` selects between those routes. | Linux 7.3.8 has GSBI9 interface and UART clocks. Its MSM8960 DTSI includes the GSBI8 route and lacks a GSBI9 UART node. Stock configuration identifies both candidates. Physical pin routing, accessibility, interrupt configuration and the active early console remain open. |
| Storage | The matching MSM8960 branch uses `devb-sdmmc-rim-msmsdcc` for internal storage. The IFS SD configuration driver names clocks for all five controller instances, including SDC3. | Linux describes SDCC3, but the driver’s clock catalog alone leaves the R094 microSD slot assignment open. Verify card-detect, pin groups and supply wiring before enabling it. Keep eMMC disabled for bring-up. |
| Regulators | `proc/boot/ldo-r094.conf` labels itself for R094 Rev 1 and later. It names separate SD, eMMC, display, touchscreen and USB supplies. A dedicated `libpmic_npa-r094_rev10.so` also exists. | These are stock logical rail names. Map each required rail to the physical PMIC channel, voltage, and enable state before using a regulator binding. |
| Thermal and display | `r094_spf_config.conf` labels R094 as Rainier HSPA and configures SoC thermal sensors, the battery thermistor and I²C temperature sensors. The Rainier branch also selects dedicated display and backlight libraries. | These are stock configuration records. Treat bus wiring, calibration and panel timings as further evidence tasks. |
| RAM and reservations | The shared startup records cover multiple products. | A board-selected RAM bank and ownership map remains open. QNX’s system page has physical address-space records that can corroborate a static mapping when available through an authorized interface. |

The serial assessment uses Linux 7.3.8’s Qualcomm DTSI and GCC driver. The RAM assessment uses QNX’s documented system-page layout. [Upstream DTSI](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/arch/arm/boot/dts/qcom/qcom-msm8960.dtsi), [upstream GCC driver](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/drivers/clk/qcom/gcc-msm8960.c), [QNX system page](https://www.qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.building/topic/syspage/syspage_about.html)

## Compiled R094 reference device tree

The [R094 DTS](../../kernel/qcom-msm8960-rainier-r094.dts) adds the GSBI9 controller and UARTDM resources to the pinned Linux 7.3.8 SoC description. The pinned downstream kernel identifies GSBI9 at `0x1a100000`, UARTDM at `0x1a140000`, GIC SPI 189 and high-level interrupt triggering. The stock serial configuration independently agrees on the UARTDM address. The source uses the upstream UARTDM node style and existing GCC clocks. [Pinned Qualcomm board resources](https://github.com/LineageOS/android_kernel_sony_msm8x60/blob/e52cfeafb72d86941552af50afeb21407fb96778/arch/arm/mach-msm/devices-8960.c), [IRQ definitions](https://github.com/LineageOS/android_kernel_sony_msm8x60/blob/e52cfeafb72d86941552af50afeb21407fb96778/arch/arm/mach-msm/include/mach/irqs-8960.h), [UART interrupt trigger](https://github.com/LineageOS/android_kernel_sony_msm8x60/blob/e52cfeafb72d86941552af50afeb21407fb96778/drivers/tty/serial/msm_serial_hs.c)

The host compiled the source with `cpp` and `dtc`, then queried the generated DTB with `fdtget`. GSBI9, its UART, and both inherited MMC controllers report `disabled`. The copied reference memory node was removed. Two consecutive builds produced byte-identical output. The generated file is `artifacts/firmware-2639/rainier-r094-reference.dtb` with SHA-256 `d07c275a9ad787b977abd11031c319d7154734bb0dd6bb27e759b99386b7f9b3`. `dtc` reports a GSBI1 I²C/SPI duplicate-unit-address warning in the shared SoC DTSI. The reference DTB has no verified board RAM or active console configuration. Q5 runtime remains untested.

| Supporting IFS file | SHA-256 |
| --- | --- |
| `proc/boot/ifs_variables.sh` | `77b6cee3afe161bda7548eb9c17a3f2f27673eeac17c9bf0367f5f0263994fcd` |
| `proc/boot/start_serial` | `bbc674c4d491c0e7685189c715807180e97f5ba8eb98156fe7b56bb89a2bc942` |
| `proc/boot/devcfg_sd_asic_AF.so` | `882ca4d7ad4ed7e48660572ceae2daa47c87859b5513aea786399b057fc80829` |
| `proc/boot/ldo-r094.conf` | `ffd0f4b5565bbb936cceccf4f1b6911783c47783d1db679936628f5b55511f74` |
| `proc/boot/r094_spf_config.conf` | `2e069440cc49f485f53ff01bca087239ed845955d9b63434e7e5fc4a8c10a0fe` |
| `proc/boot/libpmic_npa-r094_rev10.so` | `2895d784b952be46d8876eed4396425d1ec60706d5a24c979a57a008b33f433d` |
