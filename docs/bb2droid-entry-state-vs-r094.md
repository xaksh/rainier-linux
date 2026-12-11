# What the bb2droid kernel assumes BB10 already set up, checked against R094

Offline reading of the Classic board patch series in bb2droid (`kernel/msm8960/patches/`, pinned `d82253ba…`). The kernel is entered from a running BB10, so it does **not** bring the SoC up from reset: it inherits clocks, rails, pins and PLLs in the state BB10 left and only re-enables the few branch clocks it needs. This note lists, from the patches, exactly which clocks and power rails it assumes are already live, then checks each against what Rainier knows about R094 (the Q5, BB10 10.3.2.2639). It is reading and analysis only; no device was touched.

The one-line conclusion: the **approach** (take over, do not initialise) transfers to the Q5, but **every concrete value below was measured on the Classic and is board- and firmware-specific.** For R094 almost none of these values are known, because the one live diagnostic read was refused (see [memory-map.md](memory-map.md)). So the patches are a map of *what Rainier must measure on its own phone*, not values to copy.

## The structural assumption (patch 0006, 0008)

`board-q20.c` registers only the GIC, the timers and a RAM console. Patch 0008, "skip SoC init that has nothing to stand on," disables the Qualcomm init paths that would otherwise run and fault, because the board starts **no RPM, no clock controller, no PMIC and no IOMMU driver**:

| Stock init | What bb2droid does instead | Why it matters for Rainier |
| --- | --- | --- |
| `msm_rpmrs_init` (sleep levels) | returns early; idle stays at WFI | A mainline 7.3.8 kernel that registers the RPM and asks for sleep levels assumes an RPM the board never started |
| `msm_cpu_pwrctl_init` (CPU0 power ctl) | left as BB10 programmed | Entering from a live OS, not reset |
| `iommu_init` / `msm_iommu_init` | not run; SMMUs left as BB10 set; **no SMEM write** | Writing SMEM or re-initialising SMMUs can hit the modem/secure world |
| `msm_mpm_init` | does not take the RPM's MPM IRQ | No RPM |
| `pet_watchdog` | guarded against NULL `msm_wdt_base` | No stock watchdog device registered |
| SoC id (`socinfo`) | forced to `MSM_CPU_8960` (SMEM record not usable) | `cpu_is_msm8960()` is otherwise false and breaks everything downstream |
| IMEM `0x2A03F000` | dropped from the static I/O map | Holds BB10 data, not the download cookie |

A restart is a watchdog bite; `mach-msm/restart.c` is not built. `PHYS_OFFSET` is moved to `0x90000000` so nothing below BB10's RAM is touched.

## Clocks the kernel assumes are already running

Measured on the Classic and left alone unless noted. None is set up from reset.

| Clock | State at entry (Classic) | What the kernel does |
| --- | --- | --- |
| Both Krait cores + L2 | Running at whatever BB10 left; no clock driver; HFPLLs/muxes untouched | Nothing; delay loop is timer-calibrated (13.5 BogoMIPS at any rate). Cores never frequency-scaled (0048) |
| CXO buffer (`msm_xo`) | BB10's vote stands | Vote call shimmed to a no-op (0009) |
| USB controller clocks (×4) | Running as BB10 programmed | Requested as **dummy clocks**, never reset or gated (0009) |
| MDP core clock | PLL8 / 5 = 76.8 MHz, MN counter enable set by BB10 | Re-enables AHB branches of DSI1+MDP, `mdp_axi`, `lut_mdp`; keeps the core rate BB10 set (0024) |
| DSI1 PLL + link clocks | Powered down (panel lit from its own memory, lanes in ULPS) | Optionally re-raised to 474 MHz by the `dsi` step (0024); off by default |
| Multimedia fabric (`mmfab`, `mdp_axi`, `gmem_axi`) | ~3.375 MHz; RPM `MM_FABRIC_CLK` = 0 | Optionally asks the RPM once for a higher rate (0041); otherwise left slow |
| GPU `gfx3d_clk` | — | Set to 128 MHz from **PLL8 / 3** (PLL2 stays off); optional 192 MHz from PLL8 × 1/2 (0049) |
| SDC3 clocks | — | Board provides PLL8-derived 400 kHz / 24 / 48 MHz only when the card rails are already on (0022) |

Pattern: the kernel relies on PLL8 and the HFPLLs being up (BB10's doing) and refuses to touch PLL2, the RPM-owned fabric, or the Krait rail/clock muxes.

## Power rails the kernel assumes are already on

The kernel **never writes a PMIC regulator.** R094 and the Classic both drive the PMIC with `ldo-pm892x.so`, i.e. the PM8921/PM8922 family, so the mechanism matches; the register values do not.

| Rail (Classic) | State at entry | How the kernel treats it |
| --- | --- | --- |
| Krait rails PM8921 **S5 / S6** (via SAW2) | As BB10 last set through SAW2 | Read-only through SAW2; never scaled (0048) |
| **VDD_DIG = S3**, **VDD_MEM = L24**, S8, L23 | BB10's values | Read-only from the RPM status page; GPU step reads S3 (`0x0010808C`) to decide if >128 MHz is safe (0048, 0049) |
| microSD **PM8922 L6 / L7** (SSBI `0x0B8` / `0x0BA`) | On only while BB10 reads the card: idle `0x7d/0x66`, active `0xdd/0xc6` | Read over SSBI; if not `0xdd/0xc6` it registers nothing. A fake regulator only *reports* 1.8 V so the driver sets the IO pad switch (0022) |
| USB `HSUSB_3p3`, `HSUSB_1p8`, `HSUSB_VDDCX` | As BB10 left | Fake regulators that only remember the requested level; no RPM request (0009) |
| Display panel bias + backlight | Panel lit, bias/backlight as BB10 left | Not touched; `q20_fb` brings up only SoC-side DSI/MDP, not rails (0024) |

So the kernel's hard rail dependencies at entry are: the Krait rails (S5/S6), VDD_DIG/VDD_MEM, and — only for the features that use them — the microSD supply and USB supplies, all left in a known state by BB10.

## Gap check against R094 (the Q5)

| Item the kernel assumes | R094 evidence Rainier has | Gap / flag |
| --- | --- | --- |
| PMIC is PM8921/PM8922 family | **Confirmed**: R094 uses `ldo-pm892x.so` (ifs `ldo-start`) | Low risk. Family matches; exact part/rev and rail map still unconfirmed |
| Logical rails: sd, disp_prim, disp_prim_dsi, tscreen, emmc, usb_hs1, hfpll, clk_regime_dig/mem, mem | **Named** in `ldo-r094.conf` (NPA logical names) | These are names, not SSBI addresses or values. The Classic's `L6/L7 = 0x0B8/0x0BA`, `0xdd/0xc6` etc. are **not** transferable. Must read R094's own PMIC map |
| Krait rails S5/S6 via SAW2, VDD_DIG S3, VDD_MEM L24 | None (no live register read on R094) | **Unknown on R094.** SAW2 voltages follow the chip's PVS/speed bin and differ per unit. Must be read live |
| PLL8/HFPLLs up at entry; PLL2 off | None | **Unknown.** Plausible (same SoC, same stock design), but unverified. The whole "rely on PLL8" scheme depends on it |
| MDP core clock 76.8 MHz, DSI PLL 474 MHz, panel lit in command mode | Q5 is 720×720 like the Classic; panel part, DSI config, lane state **unknown** | **Unknown and likely different panel.** The Classic's exact DSI/MDP register values and init packets do not apply |
| microSD on SDCC3, pad reg TLMM `0x20A4 = 0x1edb` | Rainier's R094 DTS leaves SD on **SDCC3** disabled; pin group/rail/card-detect unknown | **Unknown.** Classic pad value and the L6/L7 rail check must be re-derived; Q5 SD controller instance not yet confirmed |
| USB PHY tuning ULPI `0x80-0x83 = 0x44 3B 34 13` | Rainier decoded the **same** stock tuning `A=0x44,B=0x33,C=0x34,D=0x13` from R094 `ifs_variables.sh` (one byte differs: B) | **Near match**, independently from R094's own firmware. Promising; confirm the B byte (0x33 vs 0x3B) |
| CPU0 power control, SMMUs, IMEM left as BB10 set | None | **Unknown** but the "leave alone" rule is safe to carry over regardless |
| Machine id / socinfo forced to MSM8960 | R094 stock reports `MSM8960_V3.2.1.1` | Confirmed MSM8960; the socinfo-force trick applies equally |

## What this means for Rainier's kernel path

1. **The dependency to reproduce, not inherit, is the clock/rail tree.** A first Rainier kernel must likewise register no RPM/clock/PMIC driver and must leave PLL8, the HFPLLs, the Krait rails and VDD_DIG/VDD_MEM exactly as BB10 leaves them. A stock mainline 7.3.8 MSM8960 kernel does the opposite (it probes GCC, RPM and regulators from reset), so it would need the same "skip SoC init" treatment patch 0008 applies — this is the concrete form of the earlier "no-bootloader start" risk.
2. **Every concrete value is a measurement task on the Q5**, doable offline-from-the-device with a BB10 root shell reading registers (the equivalent of bb2droid's `tools/register-dump`, `physmem-read`, `/proc/q20_clk`). Until then they are all UNKNOWN for R094. These are on-device steps, outside this standalone thread, and need recovery in place first.
3. **Two independent encouragements** that Q5 ≈ Q20 here: the PMIC family matches (`pm892x`), and the USB PHY tuning Rainier decoded from R094 firmware matches the Classic's to within one byte. Neither removes the measurement work.
4. **Highest-risk R094 unknowns**, in order: the Krait/VDD rails and PLL state at entry (a wrong assumption faults immediately); the microSD rail check values and SD controller instance; the panel/DSI configuration (different panel likely). The display is cosmetic for a first boot; the rails and PLLs are not.

A minimal first Rainier kernel should therefore target the `q20_defconfig` shape — GIC, timers, RAM console, watchdog takeover, nothing else — precisely because it depends on the fewest of these inherited values.

## Live read attempt over developer mode (2026-12-08)

The operator connected the Q5 by USB with developer mode on and authorised a read-only session on the PC. The project's allowlisted discovery probe (`tools/hardware-probe/probe_bb10.py`) returned HTTP 200 and confirmed, live: ModelName `SQR100-3`, SystemMachine `MSM8960_V3.2.1.1_F_R094_Rev:14`, PlatformVersion `10.3.2.2639`, 720x720, `DeveloperModeEnabled=1`, FlashSize `6341771264`. This matches the DTS target and the firmware decode.

**None of the three values this note needs could be read.** BB10 developer mode enables only the HTTP discovery page and app sideloading, not a shell:

- **GSBI9 UART input clock** — not read. Needs a shell and privileged register access.
- **RAM bank layout** — not read. `pidin syspage=asinfo` needs a devuser SSH shell, which requires `blackberry-connect` to push a key to the phone (a write, outside the read-only scope). A prior attempt that did push a key was still refused by BB10 (`Operation not permitted`), see [memory-map.md](memory-map.md).
- **PMIC / power-rail state** — not read. Needs privileged (root) register access that developer mode does not grant.

Nothing was written to the phone or the PC. The read-only developer connection confirms board identity but cannot supply the inherited clock, rail or RAM values. The reliable source for the console clock and rail state remains the QNX startup image and the R094 config files in the firmware evidence; the RAM bank layout remains the memory-controller trace in [ram-layout-sketch.md](ram-layout-sketch.md), pending either an authorised privileged read or further firmware decode.

### Rooted-shell attempt (2026-12-08, later)

The operator ran read-only commands himself in an on-phone terminal after rooting:

- `pidin syspage=asinfo` → `operation not permitted`. The shell was **not** effectively privileged, so the RAM/system-page map is still unread. (`id` returned `mksh: id: not found` — QNX's shell has no `id` applet; it says nothing about privilege.)
- `pidin info` → reported the CPU as **QCT Krait MP, 1512 MHz**, plus FPU data.

New live datum: the Krait **core** clock is 1512 MHz on this R094 handset (first on-device confirmation; consistent with an MSM8960 Krait). Note this is the CPU clock, **not** the GSBI9 UART input clock the console needs — that is a separate, lower peripheral clock and was not read. A genuinely privileged shell (root) is still required before `pidin syspage=asinfo` will return the memory map; even then, the UART clock and PMIC rail registers need a physical-memory read tool that is not present on the phone.
