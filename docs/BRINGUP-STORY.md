# Bring-Up Story: Boots #1 → #26

A condensed engineering log of how we took the BlackBerry Q5 (`SQR100-3` / `MSM8960` / `R094 Rev 14`) from stock BB10 to a rock-solid dual-core mainline Linux 7.3.8 pocket workstation.

---

## Phase 1 — Discovery & Safe RAM-Only Boot (Boots #1–#10)
- Captured live Q5 `pidin syspage=asinfo` memory banks on BB10 `10.3.3.3216` to carve out TrustZone (`0x8f700000`), Q6/LPASS (`0x88400000..0x8ebfffff`), EFS, and BB10 `preservedmem` (`0xbf1f7000..0xbfff6fff`).
- Built `handoff-loader`, `pmem-object`, and `tzwdt-state` with `DEVICE=rainier` from upstream `bb2droid`.
- Verified first mainline Linux 7.3.8 boot in RAM with USB NCM Ethernet (`172.16.42.1`) and internal eMMC `&sdcc1` hard-disabled.

## Phase 2 — Unlimited Uptime & Persistent Storage (Boots #11–#18)
- **Watchdog #1 (PM8922 TFT, 53 s):** Ported `rainier_tft.c` to disable PM8922 `SSBI 0x2B1` (`rainier.tft=off`).
- **Watchdog #2 (TrustZone `bide-msm8x60`, 480 s):** Ported `rainier_tzwdt.c` + `rainier_tz_smc.S` to inherit `tzwdt-state`'s rolling SHA-256 `Q20Z` block and pet TrustZone on CPU0 every 240 s (`52+ min` single-core verified).
- **External microSD (`SDCC3`):** Brought up `mmcblk0p2` in PIO mode with Debian 13 `trixie` (`armhf`) and expanded to **59 GB** (`56 GB free`).

## Phase 3 — Display, 35-Key Keyboard & Desktop (Boots #19–#23)
- **720×720 60 Hz Display (`rainier_fb.c`):** Ported MDP4 + DSI1 takeover with BB10 PPS `wakeupDevice` prior to handoff.
- **35-Key Physical Keyboard (`pm8921_keypad`):** Patched mainline `pmic8xxx-keypad.c` to preserve BB10's inherited `KEYP_CTRL`/`KEYP_SCAN` registers (eliminated stuck keys) and decoded the full 5×7 Q5 matrix from BB10's `keypad_bb35.conf`.
- **Desktop & Sysadmin Stack:** Installed X11 `fbdev`, `i3`, `i3status`, `rofi`, `xfce4-terminal`, `tmux`, `htop`, `ZeroTier 1.16.2`, and crafted a full 35-key `/root/.Xmodmap` (`Esc`, `Tab`, `Ctrl`, numbers, symbols, arrows).

## Phase 4 — Dual-Core SMP & 48 MHz Wi-Fi (Boots #24–#25)
- **Dual-Core SMP (`nproc = 2`):** Ported `bb2droid` patch `0030` (`platsmp-q20.c` / `headsmp-q20.S`) to mainline 7.3.8 (`rainier_smp.c` + `rainier_headsmp.S`, `CPU_METHOD_OF_DECLARE("qcom,rainier-park-smp")`). CPU1 releases cleanly from `handoff-loader`'s park stub in 6 ms.
- **30× Faster Wi-Fi (`SDCC4` / `brcmfmac`):**
  - Boot #24 hit `sdc4_clk status stuck at 'off'` (`-EBUSY`) because `assigned-clock-rates = <48000000>` matched BB10's gated 48 MHz rate so `gcc-msm8960` skipped `clk_rcg_configure()`.
  - Boot #25 fixed it with `assigned-clock-rates = <24000000>`, `cap-sd-highspeed`, `max-frequency = <48000000>`, `8 mA / 6 mA` TLMM drive strength, and `brcmfmac.roamoff=1` → **~600 KB/s (4.8 Mbps)** sustained with **zero `MCI DATA ERR`s**.

## Phase 5 — Hunting & Killing the 41-Minute SMP Freeze (Boot #26)
- **Symptom:** Both dual-core Boots #24 (~35 min) and #25 (56.2 min) silently froze while USB NCM stayed `Up`.
- **Forensics:** Rebooted to BB10 and dumped `ramoops` preserved memory (`0xbff57000`) with `pmem-object`. Found `rcu_preempt` stalls detected by CPU 1 with CPU 0 permanently stuck at `default_idle_call+0x4c` (the exact instruction after `cpsie i`) and `dynticks` unchanging across 7 consecutive stalls — proving an infinite hardware IRQ storm on CPU 0.
- **Root cause:** Mainline `drivers/mfd/qcom-pm8xxx.c` never clears BB10-inherited PM8922 IRQ masks at probe, and when an unclaimed PMIC sub-IRQ fires, `generic_handle_domain_irq()` returns `-EINVAL` without masking/clearing it while `pm8xxx_irq_handler()` still returns `IRQ_HANDLED` — leaving `TLMM GPIO 104` asserted LOW forever.
- **Fix & Proof:** Patched `pm8xxx_irq_block_handler()` (`0003-rainier-pm8xxx-mask-unclaimed-bb10-irqs.patch`) to mask, clear, and log any unclaimed `pmirq`. On Boot #26, at **41 minutes (`2462 s`)**, `dmesg` logged:
  ```text
  [ 2462.362432] pm8xxx_irq_block_handler: pm8xxx: masked unclaimed pmirq 207 (block 25 bit 7)
  [ 2463.906842] pm8xxx_irq_block_handler: pm8xxx: masked unclaimed pmirq 208 (block 26 bit 0)
  ```
  Boot #26 sailed right past **1h 22m+** with zero stalls, `16+` TZ pets OK, native DTS Shift swap, `C.UTF-8` TUI rendering, `Alt + u/d` arrows, `Alt + t/g` PageUp/PageDown, and `Alt + p` (`scrot`) screenshots.

## Up Next — Boot #27
- Battery fuel gauge (`MAX17047/50` on `GSBI3 0x36` — `assigned-clock-rates = <15060000>` RCG wake fix already queued in DTS) → live battery % in `i3status`.
- 3 side buttons (`Vol+`, `Middle/Mute`, `Vol-`), backlights, power-button sleep/wake, touchscreen gestures, and Bluetooth A2DP — tracked in [`docs/todo.md`](todo.md).
