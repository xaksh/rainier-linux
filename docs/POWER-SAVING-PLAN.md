# Deeper Power-Saving Implementation Plan (Target: < 900 mW Active Idle, < 600 mW Pocket Sleep)

> **Audience:** Engineering plan for implementing deeper battery power savings on **Rainier-Linux** (mainline Linux `7.3.8`, BlackBerry Q5 `SQR100-3` / `MSM8960`).

---

## 1. Non-Negotiable Safety Rules

Before changing any code, DTS, kernel config, or running commands on the Q5:

1. **NEVER** touch internal eMMC (`/dev/emmc/uda0`, `/dev/emmc/user0`, `/dev/emmc/os*`, `/var/rootdata`, `/dev/hd0..hd7`). `&sdcc1` MUST remain `status = "disabled"` in DTS.
2. **NEVER** probe raw `0x0200A000` (AP WDT is `0x0208A000`).
3. **NEVER** run `npa_dump_qnx_asic_AF` on the handset.
4. **NEVER** run BlackBerry Passport (`MSM8974`) binaries, DTBs, or PMIC code on the Q5 (`MSM8960`).
5. **NEVER** dump `/sys/kernel/debug/regmap/500000.ssbi:pmic/registers`.
6. **ALWAYS** launch Linux boots with `--tzwdt-state /dev/shmem/rainier-tzwdt.state` after verifying `token=MATCH` (never boot without verified `Q20Z` TZ WDT).
7. **NEVER** reboot the Q5 without the user's explicit go-ahead.

---

## 2. Current Measured Baseline (Boot #31)

Measured via `MAX17047` fuel gauge (`/usr/local/bin/q5-power`, battery capacity `1,674 mAh` / `2,205 mAh` design = 76% health):

| State | Measured Power | Notes |
| --- | :---: | --- |
| Boot #30b unplugged (384 MHz fixed voltage, KBD 100%, LCD ~34%, BT UP) | **-1,420 mW** | ~4.5 h active runtime |
| Boot #31 unplugged (`q5-powerd` BAT: 384 MHz @ **950 mV** SAW2, KBD OFF, LCD 15%, Wi-Fi `power_save on`, BT DOWN) | **-1,235 mW** | **-185 mW (-13%)**, ~5.3 h active runtime |
| Boot #31 pocket sleep (Power button short-press: LCD backlight `0/4095`, KBD `0/255`, Wi-Fi ON) | **-1,198 mW** | Only **37 mW** lower than 15% LCD! |

### Key Diagnostic Insight
Turning the LM3585 LCD backlight LEDs completely off only saved **37 mW**, proving that the **~1,198 mW fixed floor** is SoC/system-level:
1. **Un-gated BB10 clocks & power domains** (`clk_ignore_unused pd_ignore_unused` on kernel cmdline) — Adreno 225 GPU, Hexagon Q6 modem, Venus/VFE/camera, audio LPASS, and unused bus/peripheral clocks stay powered (~500–700 mW).
2. **Active 60 Hz display scanout** (`rainier_fb`: MDP4 DMA_P + DSI1 video mode stays running continuously even when the backlight is at `0/4095`, ~200–300 mW).
3. **No Krait `cpuidle` deeper than WFI** (`CONFIG_ARM_QCOM_SPM_CPUIDLE` is not set; both cores sit in shallow ARM WFI instead of SAW2 Retention / SPC, ~150–250 mW).
4. **Always-on Wi-Fi / USB gadget / unused I2C sensors** (~100–200 mW).

---

## 3. Phased Implementation Plan

Execute **one phase at a time**, measuring `q5-power` unplugged after each phase so every change's exact mW delta and stability impact is known.

---

### Phase 1 — Live Clock, Power-Domain & Peripheral Power Audit (Zero Reboot, Low Risk)

**Goal:** Measure exactly which clocks, power domains, and subsystems are consuming the ~1,198 mW floor before touching kernel code.

1. **Inspect active clocks & power domains on the live Q5 (`root@<q5-wifi-ip>` over Wi-Fi):**
   - Check if `debugfs` is mounted (`mount | grep debugfs`); if not, mount it (`mount -t debugfs none /sys/kernel/debug`).
   - Dump enabled clocks:
     `awk '$2 > 0 || $3 > 0 {print}' /sys/kernel/debug/clk/clk_summary`
     (Reminder: **NEVER** read `/sys/kernel/debug/regmap/500000.ssbi:pmic/registers`!)
   - Dump active power domains:
     `cat /sys/kernel/debug/pm_genpd/pm_genpd_summary`
2. **Measure Wi-Fi (`wlan0`) and USB gadget (`ci_hdrc.0`) delta on battery:**
   - Run a short self-logging script on the Q5 that logs `q5-power` unplugged with:
     - Baseline (`wlan0` UP + `power_save on`)
     - `ip link set wlan0 down` for 15 s (then bring `wlan0` back UP automatically!)
   - Record the exact mW drop to quantify `brcmfmac` + BCM4334 SDIO draw.
3. **Audit `rainier_smp.c` for CPU1 hotplug safety:**
   - Read `rainier-linux/kernel/rainier_smp.c`. Check whether `cpu_die()` / `cpu_kill()` is implemented.
   - **Do NOT** run `echo 0 > /sys/devices/system/cpu/cpu1/online` unless `rainier_smp.c` explicitly implements safe CPU1 offline + re-online without needing the BB10 `handoff-loader` park stub.

**Expected outcome:** Exact mW attribution table for Wi-Fi, clocks, and power domains.

---

### Phase 2 — Safe Clock Gating of Unused BB10 Subsystems (High Impact, Medium Risk)

**Goal:** Stop paying for BB10-inherited clocks/rails that Linux never uses (Adreno 225 GPU, camera/VFE/CSI, Venus video codec, unused GSBIs/SSBI peripherals) **without** killing the live MDP4/DSI1 framebuffer or SDCC3 rootfs.

1. **Why we cannot blindly delete `clk_ignore_unused pd_ignore_unused`:**
   - `rainier_fb.c` inherits live MDP4, DSI1, and SMMU clocks/power domains from BB10 (notice `q20_fb=clk+smmu+bars+video` in ATAG cmdline).
   - Blindly removing `clk_ignore_unused` will gate `mdp_clk` / `dsi1_*` / `mmss_*` at `late_initcall` and blank/freeze the display (or hang the bus if an unclocked register is touched).
2. **Safe approach — Explicit Allowlist / Targeted Gating:**
   - First check `rainier-linux/kernel/rainier_fb.c` to list every clock and GDSC/power domain `rainier_fb` depends on.
   - In `rainier-linux/kernel/qcom-msm8960-blackberry-rainier.dts` (or via `clk_get` + `clk_prepare_enable` inside `rainier_fb.c`), **explicitly claim and hold** the required display/bus/SDCC clocks in Linux's clock framework.
   - Then test gating **one unused subsystem at a time** (or disabling `clk_ignore_unused` in a single test boot with `ramoops` active):
     - Target 1: `mmcc` GPU/video/camera clocks (`gfx3d_clk`, `gfx2d0_clk`, `gfx2d1_clk`, `vcodec_clk`, `vfe_clk`, `csi*_clk`, `cam_clk*`) — check if `mmcc-msm8960` is even enabled in `.config`; if not, enabling `CONFIG_MSM_MMCC_8960=y` (with `rainier_fb` clocks protected!) allows Linux to gate GPU/camera/video clocks cleanly.
     - Target 2: Unused `gcc` clocks (unused GSBIs `1, 4, 5, 7, 8, 9, 10`, unused `sdc1`/`sdc2`, `tsif`, `ce1`/`ce3`, `usb_hs2`/`usb_hs3`).
   - Keep `pd_ignore_unused` until every active power domain is explicitly claimed, then test removing it separately.

**Rollback:** Restore `clk_ignore_unused pd_ignore_unused` in `scripts/pack-q5-bundle.sh` and reboot.

**Expected savings:** **~200–450 mW**.

---

### Phase 3 — True Pocket Sleep: Suspend MDP4/DSI1 Scanout on Power Button (High Impact for Standby, Medium Risk)

**Goal:** Drop screen-off pocket sleep from `-1,198 mW` by stopping 60 Hz pixel DMA + DSI1 video-mode transmission when the user short-presses the power button.

1. **Inspect `rainier-linux/kernel/rainier_fb.c`:**
   - Check how `rainier_fb.c` initializes `MDP4 DMA_P` and `DSI1` video mode (`q20_fb=clk+smmu+bars+video`), and whether `fb_blank()` (`FBIOBLANK`) is currently implemented.
2. **Implement clean `rainier_fb_blank()` (`FB_BLANK_POWERDOWN` / `FB_BLANK_UNBLANK`):**
   - On `FB_BLANK_POWERDOWN`:
     1. Turn LM3585 LCD backlight to `0` first (prevent white flash).
     2. Stop MDP4 `DMA_P` / `DSI1` video-mode engine (`DSI_CTRL` video mode disable) and optionally gate `mdp_clk`/`dsi1_esc_clk`/`dsi1_byte_clk` **without** resetting the panel bias regulator (`LM3585` reg `0x01`) or losing DSI LP11 state.
   - On `FB_BLANK_UNBLANK`:
     1. Re-enable clocks + `DSI1` video mode + `DMA_P` scanout.
     2. Wait 1–2 frames (~33 ms), then restore LM3585 LCD backlight.
3. **Wire `/usr/local/bin/q5-pwrkeyd`:**
   - On short-press sleep: `q5-backlight off` → `echo 1 > /sys/class/graphics/fb0/blank`.
   - On short-press wake: `echo 0 > /sys/class/graphics/fb0/blank` → `q5-backlight on`.

**Risk & Mitigation:** DSI panels can be finicky on video-mode resume if the panel loses sync. Test `fb0/blank` over Wi-Fi SSH (`<q5-wifi-ip>`) with a 10-second auto-unblank watchdog command so the display always recovers if resume fails.

**Expected savings (pocket sleep):** **~150–300 mW**.

---

### Phase 4 — Krait `cpuidle`: SAW2 Retention (`PM_SLEEP_MODE_RET`) Before SPC (High Impact, Higher Risk)

> **Corrected 2026-12-27:** BB10's TrustZone accepts the warm-boot and power-down calls;
> the "constraint" below was an assumption. See [SUSPEND.md](SUSPEND.md).

**Goal:** Let idle Krait cores drop below shallow ARM `WFI` without triggering BlackBerry TrustZone's blocked warm-boot SCM path.

1. **CRITICAL TrustZone Constraint (Verified in `drivers/cpuidle/cpuidle-qcom-spm.c`):**
   - Mainline `CONFIG_ARM_QCOM_SPM_CPUIDLE` (`drivers/cpuidle/cpuidle-qcom-spm.c`) calls:
     - `qcom_scm_set_warm_boot_addr(cpu_resume_arm)` in `spm_cpuidle_drv_probe()`
     - `qcom_scm_cpu_power_down(QCOM_SCM_CPU_PWR_DOWN_L2_ON)` in `qcom_pm_collapse()` (`PM_SLEEP_MODE_SPC`)
   - **WARNING:** On BlackBerry Q5, BlackBerry's signed TrustZone blocks standard Qualcomm SCM CPU bring-up (the exact reason we use `qcom,rainier-park-smp` instead of `qcom,kpss-acc-v1` SMP!). If `qcom_scm_set_warm_boot_addr()` fails with `-EPERM`/`-EINVAL`, `cpuidle-qcom-spm` will refuse to probe; worse, if it *returns 0* but TrustZone refuses to jump to `cpu_resume_arm` on wake, **the core will hang permanently on first SPC entry**.
2. **Safe Path A — SAW2 Retention (`PM_SLEEP_MODE_RET`) + Clock Gating:**
   - Check `drivers/soc/qcom/spm.c` for `PM_SLEEP_MODE_RET` (register sequence `SPM_MODE_RETENTION` on `saw2-v1.1-cpu`).
   - Unlike `SPC` (Standalone Power Collapse), **Retention does NOT power off the CPU core and does NOT go through TrustZone warm-boot** — the core executes `wfi`, SAW2 drops core clock & retention voltage automatically, and any GIC interrupt wakes it directly in hardware!
   - Implement a minimal `cpuidle` state (or patch `cpuidle-qcom-spm.c`) that enters `PM_SLEEP_MODE_RET` around `cpu_do_idle()` (`wfi`) and restores `PM_SLEEP_MODE_STBY` on exit, without calling `qcom_scm_set_warm_boot_addr()`.
   - Test on **CPU1 first** (or with `cpuidle.off=1` fallback ready) and verify wake latency + stability across a 10+ minute soak and `q20z` TZ WDT pet cycle.
3. **Path B — Probe `qcom_scm_set_warm_boot_addr()` Return Code Only (Optional):**
   - Only if Path A is insufficient, check whether `qcom_scm_set_warm_boot_addr()` even succeeds on BB10 TZ before ever wiring `qcom,idle-state-spc` in DTS.

**Expected savings:** **~100–250 mW** across both active idle and pocket sleep.

---

### Phase 5 — Userspace Polish & Dynamic Battery Tuning (Zero Risk)

1. **Auto-suspend / runtime PM for USB & I2C sensors:**
   - Enable `auto` runtime PM on `/sys/bus/i2c/devices/*/power/control` when `q5-sensors` isn't actively polling.
   - Verify `ci_hdrc.0` USB PHY enters low-power suspend when cable is unplugged (`state == "not attached"`).
2. **`q5-status` / `q5-powerd` polling interval on battery:**
   - Relax `q5-status` update interval from 2 s → 5 s on battery and `q5-powerd` from 3 s → 5 s to minimize periodic CPU wakeups.

---

## 4. Verification & Acceptance Protocol

After **each** phase, test unplugged (no USB cable!) via Wi-Fi SSH (`root@<q5-wifi-ip>`):

1. Wait **15 seconds** after unplugging so `q5-powerd` switches to `BAT` and the `MAX17047` current average settles.
2. Run `q5-power` and record:
   - `Power` (instant & avg mW)
   - `CPU / SAW2` (`384 MHz @ 950 mV` on both cores)
   - `Peripherals` (`LCD`, `KBD=0/255`, `BT=DOWN`)
3. Press the power button briefly (pocket sleep), wait **15 seconds**, and run `q5-power` over Wi-Fi SSH to record true standby draw.
4. Verify **no regressions**:
   - `dmesg | grep -iE 'err|warn|timeout|stall|unclaimed'` is clean
   - `Q20Z` TZ WDT is active and petting (`dmesg | grep rainier-tz`)
   - Wi-Fi, touchscreen, keyboard (`Ctrl + C`, `Vol+`/`Vol-`), and wake from pocket sleep all work cleanly.

### Target Milestones
- **Good:** `< 900 mW` active idle (~7.5 h runtime), `< 600 mW` pocket sleep (~11+ h standby)
- **Stretch:** `< 750 mW` active idle (~9 h runtime), `< 400 mW` pocket sleep (~17+ h standby)

---

## Phase 1 Completion Notes (2026-12-12)

Phase 1 (live audit + battery attribution) is **done**. Full results, method,
and raw data: [`POWER-AUDIT-PHASE1.md`](POWER-AUDIT-PHASE1.md); the measurement
tool is saved as [`scripts/q5-phase1-measure.sh`](../scripts/q5-phase1-measure.sh).

Key outcomes:

- **Measured (VERIFIED):** idle floor **1,211 ± 8 mW**; Wi-Fi delta
  **179 ± 11 mW**; LCD backlight at the battery-dim level **≈ 0 mW** — pocket
  sleep is statistically identical to active idle (1,208 ± 5 mW). The ~1,200 mW
  floor is entirely SoC/system-level, confirming §2's core insight.
- **§2 attribution needs revision:** GPU/camera/video clocks are already
  hardware-gated (BB10 left them off), and `pm_genpd_summary` is empty — no
  genpd domains exist, so `pd_ignore_unused` is a no-op and domain-level power
  is invisible to Linux. Phase 2's 200–450 mW estimate is not supported at
  clock level; rescope it to the LPASS audio-interface clocks + `gsbi9_uart_clk`
  (hw-on, zero consumers; ≤ ~50 mW, HYPOTHESIS).
- **Phases 3 & 4 remain the main levers** (150–300 / 100–250 mW, HYPOTHESIS
  until implemented). Kernel prerequisites confirmed present in the running
  kernel: `CONFIG_QCOM_SPM=y`, `CONFIG_QCOM_SCM=y`,
  `CONFIG_ARM_QCOM_SPM_CPUIDLE` not set, cpuidle bound with zero states.
- **New measured lever (policy decision needed):** pocket-sleep Wi-Fi off =
  **179 mW** — the largest identified standby saving, at the cost of losing
  SSH/ZeroTier during sleep.
- **CPU1 runtime offlining is impossible** (no hotplug support in
  `rainier_smp.c`, no `cpu1/online` sysfs) — Phase 1 step 3's prohibition is
  absolute, not just cautionary.
- **Method is now proven:** per-phase settle + N raw `current_now`/`voltage_now`
  samples with offline mean ± SEM, plus a per-phase USB-cable guard. A single
  `q5-power` capture is no better than ~±40 mW; a mid-run cable reattach
  silently invalidates everything after it (both happened on 2026-12-12 before
  the guard existed).

---

## Phase 3 Outcome (2026-12-12 — Deferred)

Stopping the DSI video-mode host (`DSI_CTRL &= ~7`) on `FB_BLANK_POWERDOWN` and
restoring `DSI_CTRL` on `FB_BLANK_UNBLANK` was tested on hardware and **failed
on resume**: without a full video-mode DSI PHY re-training / re-init sequence,
the high-speed lane loses lock (`DLN0_PHY_ERR 0x88888`) and the panel stays
black until reboot. The command-mode `takeover`/`reinit` steps cannot recover
a stopped video-mode host either.

- **Resolution:** `q20_fb_blank()` in [`kernel/rainier_fb.c`](../kernel/rainier_fb.c)
  is now a **deliberate no-op** with a warning comment documenting
  `DLN0_PHY_ERR 0x88888`. `consoleblank=0` is kept in
  [`scripts/pack-q5-bundle.sh`](../scripts/pack-q5-bundle.sh) as hygiene.
- **Current pocket sleep:** `q5-pwrkeyd` darkens the panel via the LM3585
  backlight (`0/4095`) while scanout continues safely.
- **Re-entry criterion:** Do **not** re-attempt stopping `DSI_CTRL` until a
  complete MSM8960 DSI1 video-mode PHY + PLL + timing re-init sequence exists
  for the Q5 panel.

Observation (minor userspace follow-up): `q5-powerd` checks
`/run/q5-screen-off` while `q5-pwrkeyd` writes `/run/q5-asleep` — aligning
both scripts on `/run/q5-asleep` prevents plugging in USB during pocket sleep
from re-lighting the backlights.

---

## Phase 4 Breakthrough (2026-12-12 — Krait `WFI` Bug Solved Live!)

Full engineering details and next-agent handoff: [`HANDOFF-PHASE4-KRAIT-WFI.md`](HANDOFF-PHASE4-KRAIT-WFI.md).

- **Root cause found:** BB10 hands off both Krait 200 (`0x511f04d4`) cores with
  `CP15 (p15, 7, Rt, c15, c0, 5) = 0x00030000`. Bit 16 (`0x10000`) is the Krait
  `WFE`-as-NOP erratum chicken bit (keep set), while **bit 17 (`0x20000`) is
  Krait's `WFI`-as-NOP chicken bit**, causing both cores to return from `WFI` in
  **296 ns** (~359,000 `WFI/sec`, 0% real sleep).
- **Verified live on Boot #32:** Clearing only bit 17 (`0x00030000 -> 0x00010000`)
  with `state1` (`CPU_RET`) disabled dropped wakeups from **359,000/s → 14–18/s**
  and achieved **99.4% / 99.6% true clock-gated `WFI` residency** on both cores
  with full stability.
- **Boot #33 (2026-12-12) — fix is permanent (VERIFIED):** `0006` v2 clears
  CPMR bit 17 only around each `WFI` (CAF `msm_arch_idle` style) and restores it
  (`CPMR = 0x00030000` outside idle on both CPUs). No module needed: **94–99%
  `state0` residency at 19–54 entries/s** over a 10-minute soak, 3/3 TZ pets OK.
- **SAW2 voltage encoding (VERIFIED by live reads):** FTSMPS band 2 = `0x80 |
  n`, `700 mV + n × 12.5 mV`. `PMIC_DATA_1[7:0]` tracks DVFS: `0x14` (950 mV)
  at 384 MHz, `0x2a` (1225 mV) at 1242 MHz; `0x1c` = 1050 mV. It is rewritten by
  `smp_set_vdd_v1_1()` on every OPP change, so tuning its table value is a
  no-op (the old "`0x1c` too low" theory is withdrawn). Retention level is
  `PMIC_DATA_0[23:16]` = `0x88` = 800 mV (BB10 leaves `0x60` there, INFERRED
  band 1 ≈ 550 mV, unused by BB10's own sequences).
- **`CPU_RET` (`state1`) result (VERIFIED, Boot #33):** it enters and exits
  without hanging (CPU1: 88–92% residency at 384 MHz, 90% at 1242 MHz). However,
  while a core is in retention, cross-CPU wakeups become very slow: 20
  `taskset` forks take 0.45–17 s instead of 0.21 s, and the both-CPU soak logged
  25 two-second stalls. A 2 ms timer on the retained core cuts this to ~8×.
  HYPOTHESIS: IPIs (SGIs) do not promptly wake a Krait core out of SAW2
  retention; it waits for its own timer. **Retention stays OFF by default**
  (`CPUIDLE_FLAG_OFF`).
- **Remaining Phase 4 work:**
  1. ~~Measure unplugged delta~~ **DONE (VERIFIED, Boot #33):** active idle
     **1,211.3 ± 7.5 → 912.0 ± 6.8 mW (−299 mW)**, Wi-Fi down **1,032.7 → 719.4 mW
     (−313 mW)**; ≈ 5.4 h → 7.2 h runtime (INFERRED). Details in the handoff doc §7.
  2. Find the SAW2/GIC wakeup configuration CAF uses for 8960 retention (IPI
     wake source) before enabling `state1` again.

## Phase 4b (Boot #34, 2026-12-12)

- VERIFIED: 384/486 MHz undervolt (900/925 mV) + microSD `noatime,commit=60` → active idle **879.8 ± 7.6 mW** (−32 mW vs Boot #33; **< 900 mW target met**). Pinned 384 MHz: 866.7 ± 3.3 mW.
- VERIFIED: USB controller unbound on battery → **824.2 ± 2.3 mW (−42.5 mW)**. Needs `q5-powerd` auto-unbind/rebind keyed on the gauge's charging sign.
- VERIFIED: SAW2 retention stops the `dg_timer` clocksource (time stalls), which is why `state1` is unusable; needs a retention-safe clocksource. Details: [`HANDOFF-PHASE4-KRAIT-WFI.md`](HANDOFF-PHASE4-KRAIT-WFI.md) §8.
