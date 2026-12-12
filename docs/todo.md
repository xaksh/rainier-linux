# Rainier (BlackBerry Q5 SQR100-3) Linux 7.3.8 — Work To Be Done

## Working & Verified Live (Boot #23)
- [x] RAM-only handoff from rooted BB10 (`10.3.3.3216`) to mainline Linux 7.3.8 + Debian 13 `trixie` (`armhf`) on 64 GB microSD (`SDCC3`, `rw`, expanded to **59 GB / 56 GB free**)
- [x] Unlimited uptime: PM8922 TFT watchdog disabled (`rainier.tft=off`, `0x2B1 = 0x46`) + TrustZone watchdog petting every 240 s (`rainier_tzwdt`, 52+ min verified)
- [x] USB NCM Ethernet + SSH (`root@172.16.42.1`)
- [x] 720×720 60 Hz Display Takeover (`rainier_fb`, MDP4 + DSI1 video mode) + BB10 PPS auto-wake before handoff
- [x] 35-key Physical Keyboard (`pm8921_keypad`, 6×8 preserved BB10 matrix, zero hangs/sticking)
- [x] **Dual-Core SMP (CPU1) + Idle Stability:** Released CPU1 (`nproc = 2`) + `cpuidle.off=1`
- [x] **BCM4334 Wi-Fi (`SDCC4` 48 MHz High-Speed):** `48 MHz` 4-bit SD High-Speed + `8 mA / 6 mA` drive strength + `power_save off` — verified **~600 KB/s (4.8 Mbps)** sustained download with **zero `MCI DATA ERR`**!
- [x] **ZeroTier `1.16.2` ONLINE** over `wlan0`
- [x] **720×720 X11 + i3 Desktop + Q5 Keymap:** `Xorg` (`/dev/fb0`), `i3-wm`, `i3status`, `rofi`, `xfce4-terminal`, plus `/root/.Xmodmap` (`Esc`, `Tab`, `Ctrl`, Arrows, `- _ / \ : ; | ~`)

## Next Up (Current Session)
- [x] **Fast/reliable `apt` path:** Installed via USB NCM HTTP/CONNECT proxy tunnel (`426 Mbps`)
- [x] **ZeroTier:** Installed `zerotier-one 1.16.2` (`armhf`, Debian `trixie` repo) — ready to start (`zerotier-one -d`) and join network once Wi-Fi is up
- [x] **Lightweight 720×720 Desktop (X11 `fbdev`):** Installed & launched `Xorg` (`/dev/fb0`), `i3-wm`, `i3status`, `rofi`, `xfce4-terminal`, `fonts-dejavu-core`, plus sysadmin tools (`tmux`, `htop`, `nmap`, `mtr`, `iperf3`, `git`, `vim`, `curl`, `gnupg`), with `/usr/local/bin/start-desktop` and `/usr/local/bin/wifi-up` helpers
- [x] **Boot #25 (`sdcc4` Wi-Fi + `cpuidle.off=1`):** Verified live — `48 MHz` SD High-Speed (`~600 KB/s`, zero errors), `cpuidle.off=1`, ZeroTier `ONLINE`
- [x] **Q5 X11 Keymap (`Esc`, `Tab`, `Ctrl`, Arrows):** Configured in `/root/.Xmodmap` (`SYM+Backspace=Esc`, `SYM+Space=Tab`, `RightShift=Ctrl`, `SYM+h/j/k/l=Arrows`, `SYM+u/i/o/p=- _ / \ : ; | ~`)

## Hardware & Kernel Backlog (Batch Later)
- [x] **SDCC4 Wi-Fi SDIO Stability (`121c0000.mmc` / `brcmfmac`):** Fixed in Boot #25 (`assigned-clock-rates = <24000000>`, `cap-sd-highspeed`, `48 MHz`, `8 mA / 6 mA`, `power_save off`) — 600 KB/s sustained, zero errors!
- [x] **LCD Backlight Control (Boot #27):** Identified Q5's `LM3585` at `0x31` on **`GSBI2`** (via `bkltHAL-rainier.so` — differs from Classic Q20's `GSBI9`!); exposed `/dev/i2c-0` and built `/usr/local/bin/q5-backlight` (writes only brightness frame `0x0f`, never touches bias reg `0x01`)
- [x] **Keyboard Backlight (Boot #27):** Replaced unused WLED stub in `rainier_tft.c` with read-first `/sys/class/backlight/rainier-kbd` (`PM8922` KPDBL `0x270..0x27F`); 4th bank (`0x278=0x0f`, right-side `p/enter` zone) queued in `rainier_tft.c` for Boot #28
- [x] **Touchscreen & Gesture Controls (Boot #27):** Brought up Synaptics `TM2425-002` (`GSBI11 0x67`, IRQ GPIO `67`, built-in `rmi4_i2c`) + `/usr/local/bin/q5-touchd` (serialized `xdotool -` pipe: swipe L/R = fast Left/Right cursor, swipe U/D = scroll, quick tap = click)
- [x] **Dual-Core SMP (CPU1):** Released CPU1 from `handoff-loader` park stub (`rainier_smp.c` + `rainier_headsmp.S`, `nproc = 2`!)
- [x] **PM8922 Unclaimed IRQ Storm Fix (Boot #26):** Patched `qcom-pm8xxx.c` (`pm8xxx_irq_block_handler`) to mask, clear, and log unclaimed BB10-inherited PM8922 IRQs + enabled `CONFIG_SOFTLOCKUP_DETECTOR` & `CONFIG_DETECT_HUNG_TASK` (verified `2h 18m+` soak!)
- [x] **Screenshots (`Alt + p`) & UTF-8 Terminal (Boot #26):** Installed `scrot` (`/usr/local/bin/q5-shot` → `/root/Pictures/q5-*.png`) and enabled `LANG=C.UTF-8` + `Encoding=UTF-8` for crisp TUI box-drawing
- [x] **Battery & Thermal Monitoring (Boot #27):** `MAX17047/50` (`GSBI3 0x36`, `assigned-clock-rates = <15060000>`) live at `/sys/class/power_supply/max170xx_battery/` and wired into `i3status` (`last_full_capacity = true`)
- [x] **Power Button Screen Sleep/Wake & Lock (Boot #27):** `/usr/local/bin/q5-pwrkeyd` on `/dev/input/event1` (`pmic8xxx_pwrkey`) — short press toggles LCD + keyboard backlight off & locks inputs (instant 0 ms wake while Wi-Fi/ZeroTier/SSH stay online); hold ≥3s cleanly reboots back to BB10
- [x] **3 Side Buttons (Vol+, Middle/Mute, Vol-) (Boot #27):** Wired 1-based PM8922 GPIOs `16 / 17 / 37` (`gpio-keys`) — `Vol+`/`Vol-` = Up/Down arrow (`Alt+Vol` = Page scroll), `Middle` = open new workspace, `Alt+Middle` = close current workspace
- [x] **Krait Per-Core DVFS (`cpufreq` + SAW2 Voltage Scaling, Boots #30–#31):** Enabled `kpss-xcc` + `krait-cc-v1` + `saw0_vreg`/`saw1_vreg` (`384–1242 MHz`, `950–1225 mV`), Wi-Fi `power_save on`, native XKB `pc+q5` keymap (`Left aA = Ctrl`, `Vol+/Vol- = Up/Down`, `Middle = Mute`), and `q5-powerd` / `q5-power` / `q5-bt` AC/BAT auto-scaling — dropped unplugged idle draw from **1,420 mW → 1,235 mW** (~5.3 h runtime)
- [ ] **Deeper Power Savings (`< 900 mW` Active Idle / `< 600 mW` Pocket Sleep) — IN PROGRESS (MAJOR BREAKTHROUGH):** See [`docs/POWER-SAVING-PLAN.md`](POWER-SAVING-PLAN.md) and [`docs/HANDOFF-PHASE4-KRAIT-WFI.md`](HANDOFF-PHASE4-KRAIT-WFI.md). **Phase 1 audit DONE (2026-12-12)** — [`docs/POWER-AUDIT-PHASE1.md`](POWER-AUDIT-PHASE1.md): measured idle floor **1,211 ± 8 mW**, Wi-Fi delta **179 ± 11 mW**, LCD panel+bias (when BB10 slept pre-handoff) **~252 mW**. **Phase 3 (DSI scanout blanking) DEFERRED** (`DLN0_PHY_ERR 0x88888`). **Phase 4 Krait `WFI` bug SOLVED LIVE (Boot #32):** BB10 left `CP15 (p15, 7, c15, c0, 5)` bit 17 (`0x20000`, WFI-as-NOP) set (`0x00030000`), causing 359,000 WFI/s (296 ns return). Clearing bit 17 (`-> 0x00010000`, keeping bit 16 WFE erratum bit set) achieved **99.4% / 99.6% true clock-gated WFI residency (14–18/s)** live on both cores! **Boot #33 (2026-12-12):** fix folded into `0006` v2 (bit 17 cleared only around each `WFI`), VERIFIED 94–99% `state0` residency, 10-min soak, 3/3 TZ pets OK. `CPU_RET` enters/exits without hanging but makes cross-CPU wakeups very slow (HYPOTHESIS: IPIs don't wake a retained core), so it stays OFF by default. `PMIC_DATA_1` tracks DVFS, so tuning it is a no-op. Unplugged active idle **1,211 → 912 mW** (−299 mW, ≈ +33% runtime), Wi-Fi down 719 mW. **Boot #34 (Phase 4b):** 384/486 MHz undervolted to 900/925 mV (stress-verified) + SD `noatime,commit=60` (SD IRQs 52/s → 0) → active idle **880 mW** (< 900 mW target met); unbinding `msm_hsusb` on battery saves another **42 mW** (824 mW). Retention root cause: it **stops the `dg_timer` clocksource**. **Next:** USB auto-off in `q5-powerd`, retention-safe clocksource, Wi-Fi boot DHCP (see handoff doc §8)
- [x] **Keyboard Layout Polish (DTS Shift Swap):** Swapped `KEY_LEFTSHIFT`/`KEY_RIGHTSHIFT` natively in DTS (Boot #26) + updated `/root/.Xmodmap` (`Left aA = Shift_L`, `Right aA = Control_L`); console TTY `SYM` keymap optional later
- [x] **Bluetooth 4.0 + BLE (`GSBI6`, Boot #30b):** BCM4334 `hci0` over 4-wire UART (`921600` baud), auto-loads `BCM4334B0.hcd` (`bt-up`), live Classic + BLE scanning (`BlueZ 5.82`)
- [ ] **Bluetooth Wireless Audio (A2DP):** Pair & stream to BT headphones/speakers over working `hci0` (PipeWire / BlueZ A2DP)
- [ ] **Internal Audio (Speaker / Headphone Jack / Mic — Hard/Stretch):** Qualcomm WCD9310 (Tabla) over SLIMbus + LPASS/Q6 DSP (not yet brought up even in `bb2droid`; BT A2DP is the practical audio path)
- [x] **Vibrator & All 4 Sensors (Boots #29–#30b):** PM8922 `VIB_DRV` (`pm8xxx_vib_ffmemless` + `q5-vibe`), GSBI12 `L3GD20` gyro + `AMI306` mag + `LIS3DSH` accel + ALS (`q5-sensors`)
- [ ] **Notification RGB LED:** PM8922 LPG RGB status light
- [ ] **Boot Polish (Userspace):** Set proper `/etc/hostname` (e.g. `q5` instead of `(none)`), auto-connect Wi-Fi + start `zerotier-one` on boot, optional auto-launch desktop
- [ ] **Persist Kernel Patches:** Save clean `mmci.c` and `pmic8xxx-keypad.c` patches into `rainier-linux/kernel/patches/` and update `build-sysadmin-kernel.sh`
- [ ] **DRM/KMS & GPU (Stretch / Phosh):** Investigate MSM MDP4 DRM + Adreno 225 (`freedreno`) if Wayland/Phosh is desired later

- [ ] **Boot #35 follow-ups:** (a) USB auto-off: `ci_hdrc_msm` unbind/rebind leaves the UDC unable to start any gadget (-2); try gadget detach + PHY LPM instead of a driver unbind; (b) L2 scaling measured ≈0 mW at idle, so drop it as a lever; (c) Wi-Fi SDIO halts under sustained bulk traffic at 48, 24 and 16 MHz (OPEN; try sdio_wq_highpri, glom off, Boot #32 kernel A/B, SDCC4 DMA); (d) next levers: retention-safe clocksource, s2idle pocket sleep, display refresh.
