# AGENTS.md — Project Rainier Engineering & Safety Constraints

This repository targets **mainline ARMv7 Linux 7.3.8 + Debian 13 (`trixie`)** on the **BlackBerry Q5 (`SQR100-3` / `MSM8960_V3.2.1.1_F_R094_Rev:14`)** via a **100% RAM-only handoff** from rooted BB10 (`10.3.3.3216` / radio `10.3.3.3217`).

Every human or AI agent working in this repository **MUST** obey these rules without exception.

---

## 1. Five Hard Safety Rules (Non-Negotiable)

1. **NEVER touch internal eMMC.**
   - `&sdcc1` (`0x12400000`) **MUST** remain `status = "disabled"` in `kernel/qcom-msm8960-blackberry-rainier.dts`.
   - Never write to `/dev/emmc/uda0`, `/dev/emmc/user0`, `/dev/emmc/os*`, `/var/rootdata`, or `/dev/hd0..hd7` on BB10.
   - All persistent Linux storage lives exclusively on the external microSD card (`SDCC3`, `/dev/emmc/sd0` in BB10, `/dev/mmcblk0p2` in Linux).
2. **NEVER probe raw `0x0200A000`.**
   - The MSM8960 AP watchdog is at `0x0208A000` (`0x0200A000 + cpu-offset 0x80000`). Probing raw `0x0200A000` aborts/resets the SoC.
3. **NEVER run `npa_dump_qnx_asic_AF` on the handset.**
4. **NEVER run BlackBerry Passport (`MSM8974`) binaries, DTBs, PMIC code, or installers on the Q5 (`MSM8960`).**
5. **NEVER dump `/sys/kernel/debug/regmap/500000.ssbi:pmic/registers`.**
   - Blindly reading all PM8922 SSBI registers can trigger hardware side effects or reset the PMIC.

---

## 2. Verified Q5 Hardware Ground Truth (`SQR100-3` / `R094 Rev 14`)

| Item | Verified Value |
| --- | --- |
| **SoC** | Qualcomm MSM8960 (2× Krait, 1512 MHz, `CPUID 0x511f04d4`), 2 GiB RAM |
| **PMIC** | PM8922 (`SSBI 0x0E8 = 0x0A`, rev 3) on `ssbi@500000`, IRQ on `TLMM GPIO 104` (level-low) |
| **Linux RAM Banks** | `0x90000000..0xBF0FFFFF` (753 MiB) and `0xC0000000..0xFFFFFFFF` (1024 MiB) — strictly excludes TZ (`0x8f700000`), Q6/LPASS, EFS, and BB10 preservedmem (`0xbf1f7000..0xbfff6fff`) |
| **Preserved Memory** | `bb2droid_trace` @ `0xbfefb000` (512 KiB; `ramoops` at `0xbff3b000`, 256 KiB); `bb2droid_park` @ `0xbff7b000` (4 KiB, CPU1 park stub + `Q20Z` TZ block at `+0x400`) |
| **External microSD** | `SDCC3` (`0x12180000`, PIO mode, `L6=2.95V`, `L7=1.80V`) |
| **Wi-Fi** | BCM4334 on `SDCC4` (`0x121c0000`, PIO, 24 MHz; the halt under bulk traffic is fixed since kernel #31, see `docs/WIFI.md`; `WL_REG_ON = GPIO 79`, `host-wake = GPIO 42`) |
| **Display** | 720×720 60 Hz (`MDP4` SPI 75 + `DSI1` SPI 82, `LDO10=2.85V`, `LDO17=1.80V`, `LDO2=1.20V`) |
| **Keyboard** | 5×7 matrix on `pm8921_keypad` (`KEY_LEFTSHIFT` & `KEY_RIGHTSHIFT` corrected in DTS) + Power key on `/dev/input/event1` |
| **Battery Gauge** | `MAX17047/50` at `0x36` on `GSBI3` I2C (`gpio16`/`gpio17`, `assigned-clock-rates = <15060000>` required to wake BB10-gated RCG) |

---

## 3. BB10 Handoff Rules & Gotchas

- **CRITICAL (`pathtrust`):** On BB10, **ALWAYS** run `/proc/boot/pathtrust "!<binary>"` on newly uploaded binaries **BEFORE** executing them. Executing first causes QNX to cache `Operation not permitted` for that path until copied to a fresh filename. Never work in `/tmp/<folder>` on BB10: it lands on the internal eMMC. Data goes to `/dev/shmem` (RAM); the tools run from the installed Start Linux app (`docs/BB10-APP.md`).
- **Fresh `tzwdt.state`:** Export via `tzwdt-state export /dev/shmem/rainier-tzwdt.state` and verify `token=MATCH` with `left_s > 60` before invoking `handoff-loader`.
- **Screen + microSD wake:** Ask the user to **tap the Power button on BB10** right before `handoff-loader` (VERIFIED: `msg::wakeupDevice` to `/pps/system/navigator/control` does NOT re-light the panel/LM3585 once BB10 has powered them off), and run a brief `dd if=/dev/emmc/sd0 of=/dev/null` read immediately before `handoff-loader` so display rails and SDCC3 rails are active at handoff.
- **Post-mortem crash logs (`ramoops`):** After any freeze or panic, reboot back to BB10 and dump `0xbff57000` via `pmem-object read pa:bff57000:6000 ...` *before* launching another handoff.

---

## 4. Development & Repo Hygiene

- **Batch kernel rebuilds:** Track hardware/kernel backlog items in `docs/todo.md` and batch multiple changes per boot rather than rebooting for single small tweaks.
- **Never commit secrets or large binaries:** Keep Wi-Fi PSKs, ZeroTier network IDs, SSH keys, PINs, serial numbers, raw dumps, `zImage-dtb`, `*.bundle`, and `artifacts/*` out of Git.
- **Evidence tagging:** For unverified hardware assertions, tag as `VERIFIED`, `INFERRED`, `HYPOTHESIS`, or `UNKNOWN` and record the source/measurement method.
- **Clean attribution:** Preserve SPDX headers (`GPL-2.0-only` for Linux kernel files, `MIT` for project docs/scripts) and credit upstream `bb2droid` where derived.
