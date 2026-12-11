# Rainier hand-off bring-up kernel

A second kernel profile that adapts Rainier's Linux 7.3.8 to the bb2droid-style hand-off: entered from a running BB10, it programs none of the SoC and inherits the clock and power state BB10 left. It mirrors bb2droid's q20_defconfig philosophy — "the board registers only the GIC, the timers and a RAM console" — on an upstream multiplatform kernel. Offline work; validated in QEMU only. [Entry-state analysis](bb2droid-entry-state-vs-r094.md), [hand-off analysis](bb2droid-handoff-analysis.md)

## What was changed, and why this shape

bb2droid runs Linux 3.4 and patches `arch/arm/mach-msm/*.c` to make board init return early (its patch 0008, "skip SoC init that has nothing to stand on"). Upstream 7.3.8 has no such board-init C — `mach-msm` was removed from mainline and the platform is driver-model plus device tree. So the faithful upstream analog is not a C patch but a **configuration that declines to build the drivers that probe and reprogram the SoC.** That is `kernel/config/rainier-handoff.fragment`, applied on top of `qcom_defconfig`.

Removed (confirmed off after `olddefconfig`):

| Area | Symbol(s) removed | bb2droid parallel |
| --- | --- | --- |
| Clock controller | `COMMON_CLK_QCOM` (takes `MSM_GCC_8960`, `MSM_MMCC_8960`, `MSM_LCC_8960` with it) | No clock driver; cores/PLLs left as BB10 set |
| RPM + rails | `MFD_QCOM_RPM`, `QCOM_SMD_RPM`, `REGULATOR_QCOM_RPM` | `msm_rpmrs_init` returns early; no RPM, no rail writes |
| IOMMU | `QCOM_IOMMU`, `ARM_SMMU` | `iommu_init`/`msm_iommu_init` skipped; SMMUs left, no SMEM write |
| Pin control | `PINCTRL_MSM8960` | Pins left as BB10 muxed them |
| MSM serial | `SERIAL_MSM` | (console handled separately; see the gap below) |
| GSBI wrapper | `QCOM_GSBI` | enabled per-feature only |
| Restart / SPM / idle / freq | `POWER_RESET_MSM`, `QCOM_SPM`, `CPU_IDLE`, `CPU_FREQ` | restart is a watchdog bite; cores not scaled; idle stays at WFI |

Kept: `ARCH_QCOM` (SoC family identity), GIC and the architected timer (from the defconfig), `HIGHMEM` for 2 GiB, SMP, and — for emulation only — `ARCH_VIRT` + `ARM_PSCI` + PL011 console + a RAM-backed root. The regulator *core* (`CONFIG_REGULATOR=y`) stays because something else selects it, but no Qualcomm regulator driver is built, so it programs nothing.

## QEMU result (2026-12-08)

`make rainier-handoff-kernel && make test-rainier-handoff`. Built with the locked ARM cross compiler; booted on QEMU `virt` with 2 Cortex-A15 cores and 2 GiB. Result:

- boots to the probe as PID 1: `armv7l`, both CPUs online (`0-1`), MemTotal 2057408 kB with 1310720 kB highmem;
- **none** of `gcc-msm8960`, `msm_serial`, `msm8960-pinctrl`, `gsbi` is registered — the kernel brings up no SoC clock tree, rails, pins or MSM UART of its own. This is the stripped-init state, proven present rather than argued.

## The honest limit — what QEMU does and does not show

QEMU `virt` is **not** an MSM8960. Its console is a PL011 with its own fixed clock from QEMU's device tree, and it has no GCC, RPM or regulators to probe in the first place. So this run shows two real things — the stripped config is **coherent and boots**, and the SoC-init drivers are genuinely gone — but it **cannot** show that the hand-off survives on the Q5. The thing that would actually break on real hardware is invisible here.

### The gap this exposes: the console needs an inherited clock

On a real MSM8960 the MSM UART (GSBI9, the stock console) gets its clock from the GCC. With `COMMON_CLK_QCOM` removed there is no GCC, so a straight `SERIAL_MSM` + GSBI9 kernel would find no clock and never probe — exactly the failure mode the entry-state analysis predicted. bb2droid's 3.4 kernel sidesteps this with board-file **dummy clocks** that "keep running as BB10 programmed." The upstream-correct equivalent is to model the inherited state in the **device tree** with fixed-clock nodes, so the UART and GSBI bind to a clock without any driver reprogramming the hardware. Sketch (rates are the open question, not asserted here):

```dts
/* hand-off overlay idea: the UART's clocks are whatever BB10 left on */
handoff_iface_clk: handoff-iface-clk { compatible = "fixed-clock"; #clock-cells = <0>;
    clock-frequency = <0>; /* UNKNOWN: GSBI9 AHB rate BB10 left — must be measured */ };
handoff_core_clk: handoff-core-clk  { compatible = "fixed-clock"; #clock-cells = <0>;
    clock-frequency = <0>; /* UNKNOWN: UARTDM core rate — must be measured */ };
&gsbi9_serial { clocks = <&handoff_core_clk>, <&handoff_iface_clk>; };
```

Those frequencies are hardware facts to be read from the running phone (or found in evidence), not guessed — `AGENTS.md` forbids inventing them, so the R094 DTS is left unchanged and this stays a documented template. Building that overlay and proving the MSM UART binds to a fixed clock would need the rates first.

### Also not covered

- **Watchdogs.** A real hand-off resets in under a minute (PMIC) to ~10 minutes (TZ) unless the kernel services all three. The AP-watchdog piece is now addressed by the takeover hook (E34, QEMU-proven); the PMIC (SSBI) and TrustZone (SMC) pieces remain. The TZ part is firmware-build-specific — and the handset now runs the profiled build 10.3.3.3216 (E35/E36), whose TZ binaries are bit-identical to bb2droid's Classic 3216 set.
- **Memory/entry.** The emulated kernel uses QEMU's banks and PL011, not the R094 ATAG/DTB entry at `0x90000000`-style addresses. The boot-protocol bridge (appended DTB) is still unbuilt.

## Where this leaves the kernel work

- There is now a **bare, buildable, booting** Rainier profile that reprograms no SoC state — the right starting shape for a first hand-off, and the config half of bb2droid's "skip SoC init."
- The next offline step is the **device-tree side**: a hand-off variant that feeds the console (and later each peripheral) from fixed "inherited" clocks instead of the GCC. It is blocked on clock rates, which are R094 measurements — an on-device, recovery-gated step outside this thread.
- Watchdog takeover and the ATAG/DTB entry bridge remain, and both ultimately need device evidence.

Two kernels now stand in the harness: `rainier` (the board description's own MSM8960 drivers present, for schema/driver coverage) and `rainier-handoff` (bare, inherits everything). They answer different questions and both build and boot in QEMU.
