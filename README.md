<p align="center">
  <img src="docs/assets/q5-rainier-hero.png" alt="BlackBerry Q5 running Rainier-Linux 7.3.8" width="320">
</p>

<h1 align="center">rainier-linux</h1>

<p align="center">
  <strong>Mainline Linux 7.3.8 + Debian 13 (<code>trixie</code>) on the BlackBerry Q5 (<code>SQR100-3</code> / Rainier)</strong><br>
  100% RAM-only handoff from rooted BB10 — zero eMMC writes, dual-core SMP, 720×720 i3 or GPU-drawn Sway desktop, sound, cameras, deep suspend, and unlimited uptime.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Linux-7.3.8%20Mainline-22c55e?style=flat-square&logo=linux&logoColor=white" alt="Linux 7.3.8">
  <img src="https://img.shields.io/badge/Distro-Debian%2013%20trixie%20(armhf)-d70a53?style=flat-square&logo=debian&logoColor=white" alt="Debian 13 trixie">
  <img src="https://img.shields.io/badge/SoC-MSM8960%20Dual--Core%20Krait-0ea5e9?style=flat-square" alt="MSM8960 Dual-Core">
  <img src="https://img.shields.io/badge/Boot-RAM--Only%20(eMMC%20Disabled)-f59e0b?style=flat-square" alt="RAM-Only">
  <img src="https://img.shields.io/badge/License-MIT-64748b?style=flat-square" alt="MIT License">
</p>

---

## Acknowledgements & Inspiration

This project stands on the shoulders of giants. **Rainier-Linux would not exist without:**

- **[`bb2droid`](https://github.com/meowingwhitey/bb2droid) by `meowingwhitey`** — The groundbreaking BlackBerry Classic (Q20 / MSM8960) research project that pioneered the BB10-to-Linux RAM-only handoff loader (`handoff-loader`), TrustZone watchdog state exporter (`tzwdt-state`), CPU1 park stub, preserved-memory diagnostics (`pmem-object`), and MDP4/DSI1 display takeover. We ported and adapted these mechanisms to **mainline Linux 7.3.8** on the **BlackBerry Q5 (`SQR100-3` / `R094 Rev 14`)**.
- **The BlackBerry 10 rooting & preservation community** — For documenting BB10 `10.3.3.3216` root access, `pathtrust`, and QNX system-page forensics.
- **Mainline Linux `arm` & `qcom` maintainers** — For keeping MSM8960 (`gcc-msm8960`, `pm8xxx`, `i2c-qup`, `ci_hdrc`, `mmci`, `brcmfmac`) alive in Linux 7.x.

---

## Install It on Your Q5

Download the three files from the [latest release](https://github.com/xaksh/rainier-linux/releases/latest): `…-sdcard.zip` (the system), `…-start-linux-app.zip` (the BB10 app) and `SHA256SUMS.txt`. The `kernel` and `sources` zips are only for updates and for people who build it themselves.

Linux runs from the microSD card and from RAM. BB10 stays installed, and every restart of the phone brings you back to it.

### What you need

- A BlackBerry Q5 **SQR100-3** (Settings → About → Hardware). This is the only model it was tried on. The app stops on the others.
- BB10 **10.3.3.3216**, rooted with **AutoRoot v4**. The app stops on any other version.
- A microSD card of 4 GB or more. **Flashing erases it.**
- A computer with Windows 10/11, macOS or Linux, and a USB cable.

### 1. Back up, then root the phone

> [!WARNING]
> Rooting **erases the phone** and installs BB10 again. If the flash fails, the phone may not start any more. Use a phone you can afford to lose, and charge it well first.

1. Copy everything you want to keep to a computer, also from the microSD card.
2. Make an SSH key of your own, of the old RSA kind that BB10 understands: `ssh-keygen -t rsa -b 3072 -f q5_key`
3. Follow the instructions of AutoRoot (bb10.root.sx). bb2droid describes [the same steps on a BlackBerry Classic](https://github.com/meowingwhitey/bb2droid/blob/main/docs/install.md); the files for the Q5 are different ones, so do not use the Classic's.
4. **Before you build the image, replace `authorized_keys2` in AutoRoot's archive with your own `q5_key.pub`, and its SSH host keys with new ones.** Otherwise the key of AutoRoot's author opens your phone.

This project did not make AutoRoot and cannot help if it goes wrong.

### 2. Write the card

1. Write `…-sdcard.zip` to the card with [balenaEtcher](https://etcher.balena.io/) or Rufus. No need to unzip it. Check twice that you chose the card.
2. Take the card out and put it in again. A drive **Q5LINUX** appears. If Windows offers to format a second drive, say no: that is the Linux part.
3. Optional, in its folder `linux`:
   - `wifi.txt` with the name of your Wi-Fi on line 1 and the password on line 2
   - `authorized_keys` with your SSH public key (any kind, for example `id_ed25519.pub`)

   Linux reads both once at the next start and deletes them from the card.
4. Put the card into the phone.

### 3. Install the app

1. Start BB10, unlock the phone, leave the screen on and connect the USB cable.
2. Unzip `…-start-linux-app.zip` and run, with your key from step 1:
   - Windows: `install-app.bat C:\path\to\q5_key`
   - macOS or Linux: `sh install-app.sh /path/to/q5_key`
3. If the phone does not answer, open BlackBerry World once and try again: after some restarts that is what wakes AutoRoot's SSH.
4. When you replace an older version of the app, restart the phone afterwards.

### 4. Start Linux

1. Open **Start Linux** and tap **Check only**. It tests everything and changes nothing in the phone. It also copies your phone's own Wi-Fi, Bluetooth and camera files to the card, because we may not pass those on.
2. Tap **Start Linux**. The app may wait a few minutes for the right moment; leave it in front. Then the screen goes dark for a moment and the penguin appears.
3. The first start takes longer: the system grows to the size of your card and makes its own keys.
4. No Wi-Fi yet? Open a terminal and run `q5-wifi`. `q5-help` lists the keys and commands.

**From your computer:** give the new USB network adapter the address `172.16.42.2`, mask `255.255.255.0`, then `ssh root@172.16.42.1`. This needs your key in `authorized_keys`; no password is accepted.

### Back to BB10

Hold the **Power** button for 3 seconds. If Linux hangs, keep holding it until the phone restarts. To get rid of Linux, erase the card and delete the app (hold its icon, then the bin).

### Good to know

- **It is not a phone while Linux runs.** No calls, no texts, no mobile data, **no emergency calls**.
- Whoever holds the phone is root: there is no lock screen and no password.
- Not working yet: headphone jack, earpiece, Bluetooth sound, GPS, NFC. Wi-Fi is slow (about 2.3 MB/s). The [table below](#what-works-live-today) has the rest.
- Do not share an image of a card you have used. It has your keys, your Wi-Fi and BlackBerry's files.
- If the app stops, it says why, and `linux/last-start.log` on the card has the details. Nothing has happened to the phone then.
- An update of the kernel needs the bundle **and** its modules, see the readme in `…-kernel.zip`.

There is no warranty. You do this at your own risk.

---

## What Works Live Today

Verified on a real **BlackBerry Q5 `SQR100-3` (`MSM8960_V3.2.1.1_F_R094_Rev:14`)** running BB10 `10.3.3.3216` (radio `10.3.3.3217`):

| Subsystem | Status | Notes |
| --- | :---: | --- |
| **RAM-Only Handoff** | ✅ Verified | Boots straight from BB10 into Linux 7.3.8 in ~7 s; rebooting returns cleanly to stock BB10 |
| **Start Without a Computer** | ✅ Verified | The BB10 app **Start Linux** starts the kernel from the microSD card. Last checked with the release kernel #35 (v0.1) on 2026-12-28 ([`docs/BB10-APP.md`](docs/BB10-APP.md)) |
| **Restart Into a New Kernel** | ✅ Verified | `kexec` straight from Linux, about 15 to 20 s, without BB10 ([`docs/KEXEC.md`](docs/KEXEC.md)) |
| **Dual-Core SMP (`CPU0` + `CPU1`)** | ✅ Verified | `nproc = 2` via `qcom,rainier-park-smp` (`rainier_smp.c` + `rainier_headsmp.S`) |
| **Unlimited Uptime** | ✅ Verified | PM8922 TFT WDT disabled + TrustZone WDT petted every 240 s (`2h 18m+` soak verified) |
| **720×720 60 Hz Display** | ✅ Verified | `rainier_fb` (MDP4 + DSI1 video mode), `quiet` boot → 720×720 Tux `/dev/fb0` splash + X11 `fbdev` + `i3` + JetBrains Mono |
| **GPU Desktop (`Adreno 225`)** | ✅ Works, optional | `q5-desktop sway` starts a desktop drawn by the GPU, `q5-desktop i3` goes back. Wayland programs use the GPU too (OpenGL ES 2), as the camera preview does; X11 programs do not. Needs a patched Mesa. Suspend with Sway is tested up to 5.5 minutes on USB power; a long sleep on battery is not tested yet ([`docs/GPU.md`](docs/GPU.md)) |
| **35-Key Physical Keyboard** | ✅ Verified | `pm8921_keypad` + full Q5 X11 keymap (`Esc`, `Tab`, `Ctrl`, all symbols) |
| **3 Physical Side Buttons** | ✅ Verified | `gpio-keys` on PM8922 GPIOs `16/17/37`: `Vol+`/`Vol-` = Up/Down (`Left aA+Vol` = Page scroll), `Middle` = new/close workspace |
| **Touchscreen + Gestures** | ✅ Verified | Synaptics `TM2425-002` (`GSBI11 0x67`, built-in `rmi4_i2c`) + `q5-touchd` (swipe L/R = cursor, U/D = scroll, tap = click) |
| **Battery Fuel Gauge & Thermals** | ✅ Verified | `MAX17047/50` (`GSBI3 0x36`) + MSM8960 `TSENS` (`cpu0`/`cpu1`/battery thermal zones) — live `%`, voltage, current & temp in `i3status` |
| **LCD & 4-Bank Keyboard Backlight** | ✅ Verified | `LM3585` (`GSBI2 0x31`, brightness-only frame `0x0f`) + PM8922 KPDBL 4-bank (`/sys/class/backlight/rainier-kbd`, master on/off) |
| **Haptic Vibrator** | ✅ Verified | PM8922 `VIB_DRV` (`pm8xxx_vib_ffmemless` force-feedback input + `/usr/local/bin/q5-vibe`) |
| **All 4 Sensors (`GSBI12`)** | ✅ Verified | ST **`L3GD20`** gyro (`0x6a`) + **`AMI306`** mag (`0x0e`) via IIO, ST **`LIS3DSH`** accel (`0x1d`) + ALS (`0x38`) via `/usr/local/bin/q5-sensors` |
| **BCM4334 Bluetooth (`GSBI6`)** | ✅ Verified | `hci0` over 4-wire UART (`921600` baud), auto-loads stock `BCM4334B0.hcd` (`build 2517`, `bt-up`), live Classic + BLE scanning (`BlueZ 5.82`) |
| **Krait Per-Core DVFS (`cpufreq` + SAW2)** | ✅ Verified | `kpss-xcc` + `krait-cc-v1` + `saw0_vreg`/`saw1_vreg` (`cpufreq-dt`), independent `policy0`/`policy1` across `384–1242 MHz` & `950–1225 mV` + `q5-powerd` / `q5-power` AC/BAT auto-scaling |
| **Power Button Sleep / Wake** | ✅ Verified | `q5-pwrkeyd`: a short press switches the screen off and on; hold 3 s = clean reboot to BB10. Wi-Fi and SSH stay up for the first 5 minutes, then the phone suspends if it runs on battery and no sound plays |
| **Deep Suspend** | ✅ Verified | Both cores, the L2 logic, the panel, the memory clock and both crystals off: **116 mW** on battery (47-minute test), an estimated 57 h from a full charge. The Power button and the clock alarm wake it ([`docs/SUSPEND.md`](docs/SUSPEND.md)) |
| **BCM4334 Wi-Fi (`wlan0`)** | ✅ Works on 802.11g | Uses 802.11g by default, about 2.3 MB/s. 802.11n is faster (up to 5.8 MB/s) but has dropouts. The freeze in long downloads is fixed since kernel #31 ([`docs/WIFI.md`](docs/WIFI.md)) |
| **USB NCM Ethernet + SSH** | ✅ Verified | `usb0` (`172.16.42.1/24`), instant host SSH & high-speed tunnel |
| **64 GB External microSD** | ✅ Verified | `SDCC3` (`/dev/mmcblk0p2`), full persistent Debian 13 `trixie` (`armhf`) rootfs |
| **Speaker & Microphones** | ✅ Verified | Qualcomm `WCD9310` over SLIMbus + LPASS/Q6 DSP; `play`, `rec` and `vol` on the phone |
| **Internet Radio** | ✅ Verified | `radio`, `radio jazz`, `radio stop` |
| **Cameras** | ✅ Verified | Photos with both cameras: the `camera` app (Rust) with live preview, drawn by the GPU in Sway; no V4L2 or flash yet ([`docs/CAMERA.md`](docs/CAMERA.md)) |
| **Notification LED** | ✅ Verified | All colours; works as a charging light: orange while charging, green when full. The driver switches it off for suspend, not confirmed by eye yet ([`docs/LED.md`](docs/LED.md)) |
| **ZeroTier & Sysadmin Stack** | ✅ Verified | `zerotier-one 1.16.2`, `tmux`, `htop`, `nmap`, `mtr`, `iperf3`, `scrot` screenshots (`Alt+p`) |

### Pending & Not Supported

| Subsystem | Status | Notes |
| --- | :---: | --- |
| **Wi-Fi Dropouts on 802.11n** | 🔧 Workaround since kernel #32 | Spells of minutes in which nothing sent as 802.11n arrives. None on 802.11g in a full night, so that is the default. What triggers them is unknown ([`docs/WIFI.md`](docs/WIFI.md)) |
| **Lower Voltages in Suspend** | 🔧 Next | The RPM's "vdd min" state is not reached yet; the saving is unknown |
| **Lower Power While Awake** | 🔧 Open | Idle with the screen on still draws about 850 mW; the cores are not switched off in ordinary idle yet |
| **GPU for X11 Programs, Higher GPU Clock** | 🔧 Open | X11 programs, also in i3, are still drawn by the CPU; the GPU runs at 128 MHz ([`docs/GPU.md`](docs/GPU.md)) |
| **Bluetooth A2DP Audio & Pairing** | 📋 Planned | PipeWire / BlueZ A2DP headphones & speaker streaming over working `hci0` |
| **USB OTG** | 📋 Planned | USB host mode / OTG |
| **Headphone Jack & Earpiece** | 📋 Not started | |
| **Cellular Modem, GPS, NFC** | ❌ Not Supported | Tied to proprietary BB10/Q6 firmware stacks; out of scope |

<p align="center">
  <img src="docs/assets/q5-live-screenshot.png" alt="Live 720x720 fastfetch screenshot captured on BlackBerry Q5" width="460"><br>
  <sub><em>Actual 720×720 PNG screenshot captured directly on the Q5 via <code>Alt + p</code> (<code>scrot</code>): <code>fastfetch</code> on Debian 13 <code>trixie</code>, mainline Linux 7.3.8, dual-core MSM8960, 1h 42m uptime. The Wi-Fi address is blacked out.</em></sub>
</p>

---

## How We Solved the Hard Bugs

Bringing mainline Linux 7.3.8 up on a locked-bootloader BB10 handset without touching eMMC required solving several gnarly hardware & warm-handoff quirks:

1. **The 41-Minute Freeze (Caught via `ramoops` Preserved Memory)**
   Dual-core boots initially froze silently after 35–56 minutes while USB stayed `Up`. By dumping BB10's preserved memory (`0xbff57000`, `ramoops`), we caught `rcu_preempt` stalls with CPU 0 permanently livelocked at `default_idle_call+0x4c` (the instruction right after `cpsie i`).
   **Root cause:** On a warm handoff from BB10, PM8922 arrives with BB10-enabled interrupts still unmasked. When an unclaimed PMIC sub-IRQ fired (`pmirq 207` and `pmirq 208` at 41 minutes), mainline `qcom-pm8xxx.c` returned `IRQ_HANDLED` without masking or clearing the hardware bit, pinning `TLMM GPIO 104` LOW forever.
   **Fix:** [`0003-rainier-pm8xxx-mask-unclaimed-bb10-irqs.patch`](kernel/patches/0003-rainier-pm8xxx-mask-unclaimed-bb10-irqs.patch) masks, clears, and logs any unclaimed `pmirq` on first trigger — immediately verified across a 1h 22m+ dual-core soak.

2. **30× Faster Wi-Fi (`SDCC4` 48 MHz High-Speed)**
   `brcmfmac` initially crawled at ~20 KB/s and locked up with `MCI DATA ERR 0x200` / `0x8`. Switching `sdcc4` to 48 MHz initially failed with `-EBUSY` (`sdc4_clk status stuck at 'off'`) because BB10 left the RCG gated at 48 MHz, causing `gcc-msm8960` to skip `clk_rcg_configure()`.
   **Fix at the time:** Setting `assigned-clock-rates = <24000000>` wakes the RCG out of BB10's gated state, then `cap-sd-highspeed` + `max-frequency = <48000000>` + `8 mA / 6 mA` TLMM drive strength + `brcmfmac.roamoff=1` jumped throughput to **~600 KB/s** with zero SDIO errors. Later, long transfers still stalled the chip, so the kernel now runs it at 24 MHz; that did not cure the stalls. The cause was a missing wait after each write, fixed in kernel #31 ([`docs/WIFI.md`](docs/WIFI.md)).

3. **Dual-Core SMP Without TrustZone Warm-Boot**
   `handoff-loader` parks CPU1 in a tiny `WFE` stub inside preserved memory (`0xbff7b000`). Our mainline `qcom,rainier-park-smp` driver ([`rainier_smp.c`](kernel/rainier_smp.c) + [`rainier_headsmp.S`](kernel/rainier_headsmp.S)) drains stale QNX PPIs/SGIs and releases CPU1 cleanly into Linux in ~6 ms.

4. **Unlimited Uptime Past BB10's Two Watchdogs**
   BB10 arms both a 53 s PM8922 TFT watchdog (`SSBI 0x2B1`) and a 480 s cryptographic TrustZone watchdog (`bide-msm8x60`). [`rainier_tft.c`](kernel/rainier_tft.c) cleanly disables the TFT WDT (`rainier.tft=off`), while [`rainier_tzwdt.c`](kernel/rainier_tzwdt.c) inherits `bide`'s rolling SHA-256 counter block (`Q20Z`) and pets TrustZone on CPU0 every 240 s.

5. **35-Key Physical Keyboard, Side Buttons & Touchscreen Ergonomics**
   Mainline `pmic8xxx-keypad` had to preserve BB10's inherited `KEYP_CTRL`/`KEYP_SCAN` registers so keys don't stick, and we fixed a physical `KEY_LEFTSHIFT`/`KEY_RIGHTSHIFT` swap plus 1-based PM8922 GPIO indexing (`16/17/37` per `PM8XXX_GPIO_PHYSICAL_OFFSET=1`) in [`qcom-msm8960-blackberry-rainier.dts`](kernel/qcom-msm8960-blackberry-rainier.dts). We also discovered from Q5's `bkltHAL-rainier.so` that Q5 places the `LM3585` LCD backlight on **`GSBI2`** (`0x31`) rather than Classic Q20's `GSBI9`. Together with `q5-touchd` (swipe L/R for fast cursor movement, U/D for scroll, tap to click) and `q5-pwrkeyd` (0 ms pocket sleep/wake), the Q5 behaves like a genuine pocket Linux workstation.

6. **Deep Suspend: 291 mW to 116 mW**
   With both cores off the phone still drew 291 mW. Qualcomm's power controller (RPM) switches to its sleep settings only when both cores and the L2 cache have told it, and a core's power table can only be reached reliably from that core. Switching off both crystals first hung the phone after it had woken.
   **Fix:** [`rainier_sleep.c`](kernel/rainier_sleep.c) lets each core write its own table, stops the fast CPU clocks (HFPLLs) before the crystals go off, and starts them again right after the wake.

---

## Safety First (Read Before Touching Hardware)

> [!CAUTION]
> **Rainier-Linux is strictly RAM-only.** Internal eMMC (`&sdcc1`) is hard-disabled in the Device Tree so Linux can **never** corrupt your BB10 installation.
> - **Never** re-enable `&sdcc1` or write to `/dev/emmc/uda0`, `/dev/emmc/user0`, `/dev/emmc/os*`, or `/dev/hd0..hd7`.
> - **Never** flash or boot BlackBerry Passport (`MSM8974`) kernels or PMIC code on the Q5 (`MSM8960`).
> - **Never** probe raw `0x0200A000` (AP WDT lives at `0x0208A000`) or dump the full PM8922 regmap.

---

## Documentation & Guides

- **[`docs/THIRD-PARTY.md`](docs/THIRD-PARTY.md)** — What a release contains, the licences, and where the sources are.
- **[`docs/BUILD.md`](docs/BUILD.md)** — How to build the mainline Linux 7.3.8 kernel, DTB, `rainier-boot.bundle`, and Debian 13 `trixie` microSD rootfs (Ubuntu / WSL).
- **[`docs/STAGING.md`](docs/STAGING.md)** — Step-by-step BB10 staging, `pathtrust`, `pmem-object`, `tzwdt-state`, and live handoff launch sequence, plus `ramoops` crash forensics.
- **[`docs/HOST-COMMANDS.md`](docs/HOST-COMMANDS.md)** — Exact working host-side commands (cmd.exe + WSL): build/pack, staging + pathtrust, handoff fire, verification, ramoops dump/decode.
- **[`docs/KEXEC.md`](docs/KEXEC.md)** — Restart into a new kernel straight from Linux, without BB10 (about 16 s).
- **[`docs/BB10-APP.md`](docs/BB10-APP.md)** — BB10 app that starts Linux without a computer (works since 2026-12-25).
- **[`docs/SUSPEND.md`](docs/SUSPEND.md)** — Deep suspend: what is switched off, what it saves, and the traps on the way.
- **[`docs/GPU.md`](docs/GPU.md)** — The GPU desktop: Sway, the display driver `rainier_kms`, Mesa, and what does not work yet.
- **[`docs/WIFI.md`](docs/WIFI.md)** — The fixed download freeze, the 802.11n dropouts, and the measurements.
- **[`docs/LED.md`](docs/LED.md)** — Notification light: use, registers and colours.
- **[`docs/CAMERA.md`](docs/CAMERA.md)** & **[`docs/AUDIO-ROADMAP.md`](docs/AUDIO-ROADMAP.md)** — How the cameras and the sound work, and what is left.
- **[`docs/BRINGUP-STORY.md`](docs/BRINGUP-STORY.md)** — Detailed chronological log of Boots #1 → #26 and every hardware/driver fix along the way.
- **[`docs/hardware.md`](docs/hardware.md)** & **[`docs/memory-map.md`](docs/memory-map.md)** — Verified `SQR100-3` / `R094 Rev 14` hardware manifest and QNX sysram carve-outs.
- **[`docs/todo.md`](docs/todo.md)** — Active hardware & feature roadmap (done and open items).
- **[`AGENTS.md`](AGENTS.md)** — Engineering constraints, safety rules, and conventions for human and AI contributors.

---

## Repository Layout

```text
rainier-linux/
├── README.md                  Overview, hardware status, and highlights
├── AGENTS.md                  Hard safety rules & contributor/AI guidelines
├── LICENSE                    MIT License
├── kernel/                    Mainline Linux 7.3.8 DTS, drivers (SMP, TZ/TFT WDT, FB), patches & config
├── mesa/                      Patches for the Adreno 225 (freedreno)
├── rootfs-overlay/            Commands and settings installed on the phone
├── bb10-app/                  BB10 app "Start Linux"
├── scripts/                   Kernel build, release build & check, BB10 tool build & bundle packer
├── docs/                      Build/staging guides, bring-up story, hardware manifest, memory map & roadmap
│   └── assets/                Hero image & live 720×720 Q5 screenshots
├── tools/                     Camera app, GPU tests, host USB probe & offline firmware inventory
├── boot/ & rootfs/            QEMU smoke-test & Buildroot baselines
└── research/                  BlackBerry, QNX, Qualcomm & Linux reference notes
```

---

## License

Project scripts, documentation, and original glue code are licensed under the **MIT License** ([`LICENSE`](LICENSE)). Linux kernel drivers and patches follow **GPL-2.0-only** (`SPDX-License-Identifier: GPL-2.0-only`), and upstream `bb2droid` components retain their respective licenses. A release contains more software than this repository: [`docs/THIRD-PARTY.md`](docs/THIRD-PARTY.md).
