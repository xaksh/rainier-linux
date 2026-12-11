# ADR 0002 · Use upstream Linux 7.3.8 for Rainier

**Status** Accepted for M3 platform selection.

The attached SQR100-3 reports `MSM8960_V3.2.1.1_F_R094_Rev:14` over its stock BB10 USB service. The Linux 7.3.8 A2xx catalog explicitly covers MSM8960v3 with its A225.6 entry. The phone's WebGL limits support Adreno 225 as the GPU candidate. The exact GPU chip ID and panel wiring remain open. [Live device capture](../../research/blackberry/bb10-discovery-2026-12-06.json), [graphics and board comparisons](../../research/qualcomm/silicon-and-boards.md), [upstream A2xx catalog](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/drivers/gpu/drm/msm/adreno/a2xx_catalog.c)

## Kernel bases evaluated

| Base | Applicability and maintenance | Decision |
| --- | --- | --- |
| Historical Qualcomm Android `msm-3.0` | Has MSM8960 and MSM8930 board code, including board-specific controller and regulator setup. The reviewed snapshot predates Rainier and would require maintaining a legacy port. | Use as a source reference for peripheral sequencing and names. [Pinned QuIC tree](https://android.googlesource.com/kernel/msm/+/015df42bb044519d5a4a51fe20827a38ff636fae) |
| Community MSM8960/MSM8930 work | The community tree and packages reviewed emphasize MSM8227/MSM8930, while MSM8960 Express ATT work supplies a separate board precedent with an upstream device tree. A fork adds source pinning and patch maintenance. | Use community work for related-board comparisons. [Community tree and records](../../research/qualcomm/silicon-and-boards.md#kernel-candidates) |
| Upstream Linux | Models MSM8960 and has multiple upstream board examples, together with maintained subsystem interfaces. The reviewed 6.12 and 6.18 LTS releases cover earlier A2xx models. The newer stable 7.3.8 covers the MSM8960v3 graphics variant. | Pin 7.3.8 for first bring-up and keep future Rainier board changes reviewable against upstream. [Version comparison and build](../../research/qualcomm/msm8960-reference.md) |

## Upstream coverage and Rainier dependencies

| Area | Linux support to evaluate on Rainier | Hardware evidence needed |
| --- | --- | --- |
| CPU, interrupts and timers | MSM8960 ARM Krait, QGIC2 interrupt controller and KPSS timer in the shared Qualcomm description | CPU topology, board interrupts and firmware handover state |
| Clocks, reset and pin control | MSM8960 GCC and TLMM bindings in the upstream SoC description | Clock dependencies, pin groups and line polarity for each enabled controller |
| Early console | Qualcomm MSM serial driver and UARTDM console examples | Accessible UART, board wiring, clocks and serial settings |
| SD/MMC | PL18x support and CDP/Express ATT examples | Identify the microSD controller, pin group, card detect, supplies and voltage policy |
| Regulators and power | Qualcomm RPM and regulator drivers with per-board consumers in reference trees. Suspend and idle need board validation. | Board PMIC, rails, enables, thermal monitoring, charging policy and wake sources |
| USB | ChipIdea controller and Qualcomm high-speed PHY. Linux 7.4-rc5 adds an RPM fabric-clock input worth reviewing when USB enters scope. | Port role, power, PHY routing and clock requirements |
| Display and GPU | MSM DRM includes MDP4 and MSM8960 DSI support. A225.6 references `a225_pm4.fw` and `a225_pfp.fw`. | Panel, backlight, bus and power sequence, exact GPU identification and firmware provenance |
| GPIO and input | Qualcomm pin control, GPIO and Linux input subsystems | Keyboard matrix or controller, touch bus and interrupt wiring |

The shared [7.3.8 SoC description](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/tags/v7.3.8/arch/arm/boot/dts/qcom/qcom-msm8960.dtsi) and [reference builds](../../research/qualcomm/msm8960-reference.md) support the initial upstream choice. The CDP and Express ATT DTBs describe their own boards. The first Rainier board description depends on verified console, timer, memory and power requirements. Bring up the console, timers and microSD before attempting display or USB networking.

The source archive is [`linux-7.3.8.tar.xz`](https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.8.tar.xz), SHA-256 `92e118f37ec9971bb20f91144cc5907fac4af7899f60109681ce2462e0e22eec`. [Kernel.org checksums](https://cdn.kernel.org/pub/linux/kernel/v7.x/sha256sums.asc)

M3 closes with this platform decision. A first physical boot depends on matched factory recovery evidence, a supported kernel handover and verified memory reservations. The separate [VExpress-A9 decision](0001-emulator-and-board-selection.md) continues to govern QEMU. [Recovery gate](../recovery.md), [boot prerequisites](../boot-chain.md)
