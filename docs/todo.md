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
- [ ] **LCD Backlight Control:** Identify exact Q5 backlight IC from BB10 (`backlight` daemon/config — likely external I2C chip such as LM3585 on GSBI9, or DSI DCS `0x51`) and replace the unused PM8922 WLED stub
- [ ] **Keyboard Backlight:** Wire PM8922 keypad LED backlight (`leds` class) so the 35-key keyboard lights up in the dark
- [ ] **Touchscreen & Gesture Controls:** Bring up Synaptics TM2425-002 (I2C, GPIO 89 reset, GPIO 67 IRQ, LDO8 3.0 V) + gesture daemon (`evdev` → `i3-msg`/`xdotool`) for swipe left/right (switch i3 workspaces / SSH terminals), swipe up/down (PageUp/PageDown / scroll), and tap/drag cursor control
- [x] **Dual-Core SMP (CPU1):** Released CPU1 from `handoff-loader` park stub (`rainier_smp.c` + `rainier_headsmp.S`, `nproc = 2`!)
- [x] **PM8922 Unclaimed IRQ Storm Fix (Boot #26):** Patched `qcom-pm8xxx.c` (`pm8xxx_irq_block_handler`) to mask, clear, and log unclaimed BB10-inherited PM8922 IRQs + enabled `CONFIG_SOFTLOCKUP_DETECTOR` & `CONFIG_DETECT_HUNG_TASK` (60+ min soak test in progress)
- [x] **Screenshots (`Alt + p`) & UTF-8 Terminal (Boot #26):** Installed `scrot` (`/usr/local/bin/q5-shot` → `/root/Pictures/q5-*.png`) and enabled `LANG=C.UTF-8` + `Encoding=UTF-8` for crisp TUI box-drawing
- [ ] **Battery & Thermal Monitoring:** `MAX17047/50` driver (`CONFIG_BATTERY_MAX17042=y`) & GSBI3 `0x36` DTS added; `assigned-clock-rates = <15060000>` RCG wake fix queued in DTS for Boot #27 → expose `/sys/class/power_supply/` to `i3status` (+ optional charger/TSENS from `bb2droid` `0050`)
- [ ] **Power Button Screen Sleep/Wake & Lock:** Listen on `/dev/input/event1` (`pmic8xxx_pwrkey`, already working!) — short press toggles LCD + keyboard backlight off & locks keypad (instant 0 ms wake while keeping Wi-Fi/ZeroTier/SSH alive; no deep suspend-to-RAM since TZ owns cold-boot); long press cleanly reboots back to BB10
- [ ] **3 Side Buttons (Vol+, Middle/Mute, Vol-):** Wire hardware GPIOs in DTS (`gpio-keys`) for Boot #27 — bind to **PageUp / PageDown** terminal scrolling or **i3 workspace switching** (and audio volume once BT A2DP is up)
- [x] **Keyboard Layout Polish (DTS Shift Swap):** Swapped `KEY_LEFTSHIFT`/`KEY_RIGHTSHIFT` natively in DTS (Boot #26) + updated `/root/.Xmodmap` (`Left aA = Shift_L`, `Right aA = Control_L`); console TTY `SYM` keymap optional later
- [ ] **Bluetooth & Wireless Audio (A2DP):** Bring up BCM4334 Bluetooth UART on GSBI6 (`bb2droid` patches `0057`/`0058`) for BT audio (earbuds/speakers) & BT peripherals
- [ ] **Internal Audio (Speaker / Headphone Jack / Mic — Hard/Stretch):** Qualcomm WCD9310 (Tabla) over SLIMbus + LPASS/Q6 DSP (not yet brought up even in `bb2droid`; BT A2DP is the practical audio path)
- [ ] **Vibrator & Sensors (Nice-to-have):** PM8922 `VIB_DRV` (`0054`), GSBI12 sensors (`0055`/`0056`), notification RGB LED
- [ ] **Boot Polish (Userspace):** Set proper `/etc/hostname` (e.g. `q5` instead of `(none)`), auto-connect Wi-Fi + start `zerotier-one` on boot, optional auto-launch desktop
- [ ] **Persist Kernel Patches:** Save clean `mmci.c` and `pmic8xxx-keypad.c` patches into `rainier-linux/kernel/patches/` and update `build-sysadmin-kernel.sh`
- [ ] **DRM/KMS & GPU (Stretch / Phosh):** Investigate MSM MDP4 DRM + Adreno 225 (`freedreno`) if Wayland/Phosh is desired later
