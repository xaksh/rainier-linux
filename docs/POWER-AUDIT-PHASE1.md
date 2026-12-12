# Phase 1 Power Audit — Results (2026-12-12)

> Companion to [`POWER-SAVING-PLAN.md`](POWER-SAVING-PLAN.md). Phase 1 (zero-reboot
> live audit + battery attribution) executed on the Q5 (`SQR100-3` / R094 Rev 14)
> on 2026-12-12. All figures below are **VERIFIED** on-device unless tagged
> otherwise.

---

## 1. Conditions

| Item | Value |
| --- | --- |
| Kernel | `Linux q5 7.3.8 #28 SMP PREEMPT` (built 2026-12-11 23:55 AWST), Boot #31-era cmdline (`clk_ignore_unused pd_ignore_unused … q20_fb=clk+smmu+bars+video`) |
| Power profile | `q5-powerd` BAT: both cores 384 MHz @ 950 mV (powersave), KBD 0/255, LCD raw 98/4095 (= the 15% point of the `pct_to_lcd` log curve), Wi-Fi `power_save on`, BT down |
| Gauge | MAX17047 @ GSBI3 0x36, health 76% (1,674 / 2,205 mAh), SOC 93% at start, 36 °C |
| Battery voltage | 4.113 V → 4.057 V over the ~10 min run (per-sample P = V×I compensates) |
| Device state | Idle (X11/i3 up, no user load), USB cable out for the entire run, reached over Wi-Fi SSH |
| Run window | 03:05:57 – 03:16:02 device time; cable guard never fired |

## 2. Method (v3 — the only valid run)

Each phase: settle 30–90 s, then N raw `current_now`/`voltage_now` samples ~10 s
apart; per-sample power `P = V × I`; mean ± SEM computed offline. The script
re-checks `/sys/class/udc/ci_hdrc.0/state` before and after every phase and
aborts as INVALID if the cable is reattached. Saved as
[`scripts/q5-phase1-measure.sh`](../scripts/q5-phase1-measure.sh).

History: **v1** (single-shot `q5-power` captures) could not resolve deltas —
all four states read 1,268–1,304 mW, and it measured the Wi-Fi delta *after*
restoring Wi-Fi (script bug). **v2** was invalidated 24 s in: the USB cable was
reattached, every sample went positive (+937…+1,562 µA) and `q5-powerd` flipped
to the AC profile. A single startup cable check is not enough — v3's per-phase
guard is mandatory for all future runs.

Reproducibility check: B-WLAN-UP and D-RESTORED re-measure the A-FLOOR state
+5.9 ± 8.1 mW and −10.8 ± 12.6 mW later — both within noise despite the 56 mV
battery droop. The floor is stable.

## 3. Results

| Phase | State | n | Mean | sd | SEM |
| --- | --- | :-: | ---: | ---: | ---: |
| A-FLOOR | active idle (LCD 15%, Wi-Fi up) | 8 | **1,211.3 mW** | 21.2 | 7.5 |
| B-WLAN-DOWN | `wlan0` down | 8 | **1,032.7 mW** | 22.6 | 8.0 |
| B-WLAN-UP | Wi-Fi restored | 6 | 1,217.2 mW | 7.2 | 3.0 |
| C-SLEEP-BLK0 | LCD+KBD → 0, scanout ON | 8 | **1,207.5 mW** | 15.2 | 5.4 |
| D-RESTORED | LCD 15% restored | 4 | 1,200.5 mW | 20.2 | 10.1 |

### Deltas

| Delta | Value | Tag |
| --- | --- | --- |
| Wi-Fi (BCM4334 + `brcmfmac`, power-save on, idle) | **178.6 ± 11.0 mW** | VERIFIED |
| LCD backlight 15% → 0 (scanout still running) | **3.8 ± 9.2 mW ≈ 0** | VERIFIED |
| Pocket sleep (backlight off, scanout ON) floor | **1,207.5 ± 5.4 mW** | VERIFIED |

The backlight result confirms the plan's Boot #31 insight even more strongly:
at the battery-dim level the LM3585 LEDs cost essentially nothing, and pocket
sleep is statistically identical to active idle. **The ~1,200 mW floor is
entirely SoC/system-level.**

## 4. Clock & power-domain audit (same day, zero-reboot)

From `clk_summary`, `pm_genpd_summary`, `/proc/config.gz`, and dmesg on the
live device:

- **GPU/camera/video clocks are already hardware-gated** (`gfx3d_*`, `gfx2d*`,
  `vfe_*`, `vcodec_*`, `csi*` all hw-N). The plan's "~500–700 mW from un-gated
  BB10 GPU/modem/camera clocks" hypothesis is **not supported at clock level**.
- **`pm_genpd_summary` is empty** — no genpd domains registered, so
  `pd_ignore_unused` is a no-op and Linux has zero power-domain visibility.
  The RPM bus itself is alive (`qcom_rpm 108000.rpm: RPM firmware 3.0.16878661`).
- **Hardware-enabled with zero framework consumers** (protected only by
  `clk_ignore_unused`): the full MDP4/DSI1/SMMU/AMP display clock stack (the
  display depends on it — must not be gated) **plus genuinely-unused LPASS
  audio interface clocks** (I2S mic/spare, MI2S, SLIMBUS @ 24.576 MHz) and
  `gsbi9_uart_clk`. These are the safe Phase-2 gating candidates.
- `CONFIG_MSM_MMCC_8960=y` is live (from `qcom_defconfig`, not the repo
  fragment) — the MMCC tree is framework-registered; removing
  `clk_ignore_unused` without claiming the display clocks would gate them at
  `late_initcall` and kill the panel.
- **cpuidle**: `CONFIG_CPU_IDLE=y` + menu governor, but zero drivers/states
  bound — every idle is a bare WFI. `CONFIG_ARM_QCOM_SPM_CPUIDLE` not set
  (plan claim VERIFIED). `CONFIG_QCOM_SPM=y` and `CONFIG_QCOM_SCM=y` are
  already in the running kernel (Phase-4 building blocks present).
- **CPU1 hotplug is impossible**: `rainier_smp.c` has no `cpuhp`/`cpu_die`
  support and `cpu1/online` sysfs does not exist. The plan's prohibition is
  correct and then some.
- Minor hygiene: `sdc1_h_clk` (internal-eMMC DMA clock) is *prepared* by
  `12402000.dma-controller` even though `&sdcc1` is disabled — prepared, not
  enabled; worth a DTS/driver look later, no safety impact observed.

## 5. Implications for the plan's phases

- **Phase 2 (clock gating) — rescope.** The 200–450 mW estimate rested on
  GPU/camera/modem clocks that are already off. Remaining safe candidates
  (LPASS audio interface clocks, `gsbi9_uart_clk`) are worth ≤ ~50 mW
  (HYPOTHESIS — not individually measurable at this gauge resolution).
  Domain-level savings (the real ~500 mW question) would need RPM/GDSC-level
  work that Linux currently cannot see — out of Phase-2 scope as written.
- **Phase 3 (scanout blanking) — now the top standby lever.** The plan's
  150–300 mW stays HYPOTHESIS until implemented; it is the only way to test it.
- **Phase 4 (SAW2 retention cpuidle) — unchanged.** 100–250 mW HYPOTHESIS;
  kernel prerequisites (`QCOM_SPM`, `QCOM_SCM`) are already built in.
- **New lever (policy decision): pocket-sleep Wi-Fi off = 178.6 mW measured** —
  the single largest *identified* standby saving. Trade-off: SSH/ZeroTier die
  during pocket sleep until the user wakes the device. Needs an explicit
  user decision before wiring into `q5-pwrkeyd`.
- **Phase 5** — USB PHY suspend check still deferred (cannot be mW-isolated
  with the cable-out-only protocol); polling-interval relaxation stands.

## 6. Gap to target

Pocket sleep: **1,207.5 mW now vs < 600 mW target.**

| Lever | mW | Status |
| --- | ---: | --- |
| Wi-Fi off in pocket sleep | 179 | VERIFIED (policy decision needed) |
| Phase 3 scanout blanking | 150–300 | HYPOTHESIS |
| Phase 4 cpuidle retention | 100–250 | HYPOTHESIS |
| Phase 2 audio/UART clock gating | ≤ 50 | HYPOTHESIS |
| **Best case if all hypotheses hold** | **≈ 430–780** | — |

< 600 mW is reachable only if Phases 3+4 land at the high end; otherwise the
residual floor is domain-level (Q6/LPASS/Adreno GDSC state, RPM-served rails)
and invisible to Linux as it stands — that would need a dedicated
RPM-level investigation (with `npa_dump_qnx_asic_AF` off the table per Hard
Safety Rule #3). Active idle (< 900 mW target) has the same structure: 1,211
now, Wi-Fi is 179 of it but is needed while active, so Phases 3–4 carry the
active-idle goal too.

## 7. Raw data (v3 run, /run/q5-p3-measure.log)

```text
[03:05:57] USB detached; power-mode=AC   <- q5-powerd lag; profile flipped to BAT within ~3 s
[03:05:57] == A-FLOOR: settling 30s then 8 samples x 10s ==
SAMPLE A-FLOOR -291250 4112968
SAMPLE A-FLOOR -285000 4110781
SAMPLE A-FLOOR -297500 4105312
SAMPLE A-FLOOR -301875 4103906
SAMPLE A-FLOOR -293750 4100781
SAMPLE A-FLOOR -296250 4100000
SAMPLE A-FLOOR -295000 4097812
SAMPLE A-FLOOR -300937 4096875
[03:07:37] == B-WLAN-DOWN: settling 60s then 8 samples x 10s ==
SAMPLE B-WLAN-DOWN -255625 4104843
SAMPLE B-WLAN-DOWN -259375 4105312
SAMPLE B-WLAN-DOWN -254687 4102343
SAMPLE B-WLAN-DOWN -253125 4103906
SAMPLE B-WLAN-DOWN -252187 4102500
SAMPLE B-WLAN-DOWN -246562 4100312
SAMPLE B-WLAN-DOWN -250000 4099218
SAMPLE B-WLAN-DOWN -242187 4101875
[03:09:48] wlan0 UP; addressed after ~12 s
[03:10:01] == B-WLAN-UP: settling 90s then 6 samples x 10s ==
SAMPLE B-WLAN-UP -295625 4075625
SAMPLE B-WLAN-UP -300312 4074062
SAMPLE B-WLAN-UP -299062 4072656
SAMPLE B-WLAN-UP -300625 4073281
SAMPLE B-WLAN-UP -299375 4071718
SAMPLE B-WLAN-UP -298125 4070781
[03:12:21] C: LCD raw saved=98; LCD+KBD -> 0 (scanout stays ON)
[03:12:21] == C-SLEEP-BLK0: settling 60s then 8 samples x 10s ==
SAMPLE C-SLEEP-BLK0 -294375 4068281
SAMPLE C-SLEEP-BLK0 -293437 4066875
SAMPLE C-SLEEP-BLK0 -295312 4067031
SAMPLE C-SLEEP-BLK0 -297812 4064531
SAMPLE C-SLEEP-BLK0 -294687 4062812
SAMPLE C-SLEEP-BLK0 -304375 4064062
SAMPLE C-SLEEP-BLK0 -295312 4063906
SAMPLE C-SLEEP-BLK0 -300937 4064218
[03:14:32] == D-RESTORED: settling 60s then 4 samples x 10s ==
SAMPLE D-RESTORED -296562 4058281
SAMPLE D-RESTORED -300312 4058281
SAMPLE D-RESTORED -297812 4056562
SAMPLE D-RESTORED -288750 4057968
[03:16:02] == DONE ==
```

Current in µA, voltage in µV. Per-sample power = (V/10⁶) × (−I/10³) mW.