# Rainier — Remaining Work: Optimisations, Adreno, Full Hardware Support

SPDX-License-Identifier: MIT

Snapshot 2026-12-12 (after Boot #39 was tested). Evidence tags: VERIFIED
(measured or seen on the Q5), INFERRED (from CAF/bb2droid sources), HYPOTHESIS
(untested idea), UNKNOWN. All AGENTS.md hard safety rules still apply to
every item.

Current state: mainline 7.3.8 + Debian 13 on microSD. Working: 2 cores with
DVFS + undervolt, Krait WFI, USB NCM (configfs), Wi-Fi + BT, display (BB10's
video-mode pipeline taken over by `rainier_fb`), keyboard, touch, backlights,
side keys, vibrator, 4 sensors, battery gauge. Unplugged active idle ≈ 847–880 mW
(battery 1,674 mAh ≈ 6.4 Wh → ≈ 7.3–7.5 h).

---

## 1. Power optimisations

Ranked by expected gain against effort. mW are unplugged deltas.

| # | Item | Gain | Status / risk | Where |
|---|------|------|---------------|-------|
| 1 | Wi-Fi off after 5 min pocketed | −27 mW measured on Boot #39 (Phase 1: −179 mW, older Wi-Fi setup) | Installed; `wifi-off`/`wifi-up` verified. Low risk | `q5-pwrkeyd`, `wifi-off` |
| 2 | Display scanout stop on pocket (`pocket_stop` 1/2) | SoC side only −30…50 mW (Boot #39, near noise) | Panel freezes/blacks out on restart: needs panel wake commands (see #5). Default off | `kernel/rainier_fb.c` |
| 3 | SAW2 retention cpuidle + `mpm_sclk` clocksource | −100…250 mW HYPOTHESIS | Clocksource VERIFIED (2 ms drift / 90 s). Cross-CPU wakeups still 2–3 s; next: enter retention via the TZ call CAF uses with 2 CPUs online (`SCM_L2_RETENTION`). Medium-high | patch 0006, 0008 |
| 4 | USB controller off on battery | −42 mW VERIFIED | Blocked: `ci_hdrc_msm` rebind breaks the UDC. Try gadget unbind (`UDC=""`) + PHY low-power mode instead of a driver unbind | `q5-powerd` |
| 5 | Panel asleep (DCS Display Off + Sleep In) while pocketed | the larger share: ~252 mW panel+bias when BB10 slept (Phase 1); Boot #39 baseline with a dead panel was ~190 mW lower | Needs DSI command TX in video mode (or a switch to command mode and back) and DCS Sleep Out + Display On on wake; also what #2 needs to restart the panel. Top display lever | `rainier_fb.c` |
| 6 | LM3585 bias off while pocketed | part of the 252 mW | Writes LM3585 reg 0x01, which `q5-backlight` deliberately never touches. Needs datasheet/BB10 trace first. Medium | `q5-backlight` |
| 7 | Gate unused clocks (`clk_ignore_unused` removal) | ≤ 50 mW HYPOTHESIS | Only after `rainier_fb` claims its clocks. Medium (display/bus hang) | DTS + cmdline |
| 8 | Lower DDR/bus votes (RPM) | UNKNOWN, maybe large | BB10 leaves RPM votes; Linux can't see them. Needs `qcom_rpm` client votes for EBI1/fabrics. Research | `qcom-rpm`, interconnect |
| 9 | Real suspend (s2idle) + RTC wake for the TZ watchdog | small without power collapse | Dropped for now; revisit after #2/#3 | — |
| 10 | Standalone power collapse (SPC) | larger than retention | Needs TrustZone warm-boot (`qcom_scm_set_warm_boot_addr`) to work from BB10's TZ. High risk | patch 0006 |
| 11 | Userspace: fewer wakeups | 5–30 mW HYPOTHESIS | `powertop` audit; i3status interval, `q5-touchd`/`q5-sensors` polling, ZeroTier keepalive | rootfs |
| 12 | Wi-Fi PM tuning | small | `iw wlan0 set power_save on` (done); DTIM/listen interval, `brcmfmac` `roamoff` (done) | `wifi-up` |
| 13 | Dim backlight default / auto-brightness via ALS | 0–40 mW at high levels | ALS is already readable (`q5-sensors`) | userspace |

Not worth it (measured ~0): L2 clock scaling (Boot #35), backlight 15%→0.
Wi-Fi SDIO DMA: SDCC4 BAM is unreachable from Linux (Boot #38, VERIFIED);
the halt is covered by `wifi-watchdog`.

## 2. Adreno 225 GPU acceleration

Mainline has what's needed in software (VERIFIED in the 7.3.8 tree):
`drm/msm` supports A225 (`a2xx_catalog.c`, firmware `a225_pm4.fw` /
`a225_pfp.fw`), MDP4 KMS, the 8960 28 nm DSI PHY, and `MSM_IOMMU`. The
`.config` already has `CONFIG_DRM_MSM=m`, `DRM_MSM_MDP4`, `DRM_MSM_DSI`,
`DSI_28NM_8960_PHY`, `MSM_IOMMU`. Mesa's freedreno (Gallium, `a2xx`) handles
userspace; A2xx support in Mesa is basic (GLES2-class), so expect working but
limited acceleration.

What's missing:

1. **DTS nodes** (`qcom-msm8960.dtsi` has no GPU/MDP/DSI nodes; copy the
   pattern from `qcom-apq8064.dtsi`, addresses INFERRED from CAF/rainier_fb):
   - `gpu@4300000` (`qcom,adreno-225.x`, IRQ: check CAF `irqs-8960.h`
     `GFX3D_IRQ`), clocks `core`=`GFX3D_CLK`, `iface`=`GFX3D_AHB_CLK`,
     `mem_iface`=`GFX3D_AXI_CLK`, OPPs from CAF `devices-8960.c` kgsl pdata.
   - GPU IOMMU (`gfx3d` context banks; 8064 uses `iommu@7c00000`), MDP IOMMUs
     at `0x07500000`/`0x07600000` (the SMMUs `rainier_fb` already reads).
   - `mdp@5100000` (`qcom,mdp4`), `dsi@4700000` + `dsi-phy@4700200`,
     and a panel node.
2. **Panel driver**: a `drm_panel` for LCD-58807-001-class 720×720 video
   panel. Init sequence: BB10/bb2droid (`rainier_fb_panel.h` has the 60
   stock packets for the Classic panel; the Q5 panel is VIDEO mode, so take
   its sequence from BB10's display HAL or a live BB10 DSI trace). Without a
   correct init, drm/msm must "take over" a running panel, which mainline
   doesn't do; the low-risk start is to keep `rainier_fb` for scanout and
   bring up only the GPU (render node, `/dev/dri/renderD128`) first.
3. **GPU power**: GFX3D footswitch (MMCC `GFX3D` GFS_CTL) and the GPU rail.
   Mainline 8960 has no GDSC/footswitch model for GFX3D (INFERRED); the
   footswitch may need a small `mmcc-msm8960` addition, like `rainier_fb`'s
   MDP footswitch code. Rail: CAF `board-8960-regulator.c` (UNKNOWN which
   PM8921/8922 supply).
4. **Firmware**: `a225_pm4.fw`, `a225_pfp.fw` into `/lib/firmware/qcom/`
   (bb2droid records their SHA-256 in `kernel/msm8960/gpu-fw.sha256`; they
   come from the BB10 image, don't commit them).
5. **Userspace**: Mesa (Debian `mesa-*` already includes freedreno),
   `kmscube`/`glmark2-es2-drm` to test; for the desktop, either keep X11
   fbdev + GPU render offload, or move to KMS (`modesetting` X driver or a
   Wayland compositor like `sway`/Phosh) once MDP4 KMS drives the panel.

Suggested order: (a) GPU node + IOMMU + firmware, render-node test with
`rainier_fb` still scanning out; (b) MDP4/DSI KMS with panel takeover or a
real panel driver; (c) switch the desktop to KMS.

## 3. Remaining hardware support

| Area | State | What's needed |
|------|-------|---------------|
| Internal audio (speaker, earpiece, jack, mics) | **Speaker written, UNTESTED** — card registers (Boot #65, VERIFIED); full speaker path added 2026-12-24, needs a boot. Earpiece, jack and mics not started | WCD9310 (Tabla v2) on SLIMbus + LPASS. Mainline has no `wcd9310` driver. bb2droid's proven path **adopts the Q6 DSP BB10 leaves running — no firmware load**. Full roadmap + milestones (M1.2c-3 spike → speaker/mic): `docs/AUDIO-ROADMAP.md`. BT A2DP remains the cheap fallback |
| Bluetooth audio (A2DP) | BT works | PipeWire + BlueZ A2DP; userspace only |
| Cellular modem (data, SMS, calls) | Not started | Modem is up from BB10 (not reset). bb2droid adopted SMD/QMUX channels on 3.4 (`q20_modem`). Mainline: `qcom_smd`/`rpmsg` + `qrtr`/QMI, `rmnet` over A2 BAM-DMUX (no mainline BAM-DMUX for 8960 data, INFERRED). Large, high value |
| GPS/GNSS | Not started | Lives in the modem (QMI LOC). Comes after the modem |
| Camera(s) | Photos work, front and rear | `camera` app (Rust, live preview) and `kernel/rainier_cam.c`, see `docs/CAMERA.md`. Flash and V4L2 open |
| Charging control | Charges from BB10's state | PM8921-class charger (`pm8921-charger` not in mainline). Gauge works. Need safe charge start/stop like bb2droid `q20_charge` |
| Notification RGB LED | Not started | PM8922 LPG (`leds-qcom-lpg` supports pm8921 LPG? check), DTS node |
| NFC | Unknown | Identify chip (likely NXP PN544/PN547 on I2C), then `nfc` driver + DTS |
| Proximity / hall | Unknown | Check sensors bus (GSBI12) for a proximity sensor |
| USB OTG / host | Device mode only | ci_hdrc role switch + VBUS from PMIC; ID pin |
| Suspend/resume | Not supported | s2idle path, wake sources (pwrkey, keypad, RTC, Wi-Fi OOB), TZ watchdog pet |
| SDCC3 (microSD) DMA | PIO | BAM likely unreachable like SDCC4 (Boot #38). Leave PIO |
| HW crypto / RNG | Unknown | `qcom-rng` (PRNG at 0x1a500000 on 8960?), crypto engine; nice to have |
| Thermal | Gauge temperature only | TSENS (`qcom-tsens` 8960 support exists) + thermal zones + cpufreq cooling |
| Persist patches | Done 2026-12-24 | Every change to mainline is in `kernel/patches/series-7.3.8/`; the build uses nothing else |
| Boot polish | Partly | hostname, autostart, faster boot to desktop |
| Independence from BB10 | Not started | Today every boot is a RAM handoff from rooted BB10. A boot path without BB10 is out of scope (eMMC is off-limits) |

## 4. Suggested split for parallel work

- **You (separately):** Adreno bring-up (§2 a), audio over BT A2DP, LED,
  thermal (TSENS), boot polish. All are independent of the power work and
  low risk.
- **Power thread (here):** finish Boot #39 items, then #4–#6 of §1.
- **Big projects, one at a time:** modem/QMI, MDP4 KMS + panel driver,
  internal audio.
