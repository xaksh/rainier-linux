# Staging & Launching Linux on the BlackBerry Q5

This guide walks through launching `rainier-boot.bundle` from a **rooted BlackBerry Q5 (`SQR100-3`, BB10 `10.3.3.3216`)** over USB SSH — **100% in RAM, zero eMMC writes**.

---

## 1. Prerequisites on the Handset

- Rooted BB10 `10.3.3.3216` (radio `10.3.3.3217`) with SSH accessible over USB (`169.254.0.1`, e.g. SSH alias `bbq5`).
- External microSD card inserted with Debian 13 `trixie` (`armhf`) on partition 2 (`/dev/mmcblk0p2`).
- Screen unlocked / awake.

---

## 2. Stage on BB10

**Do not use `/tmp` on BB10.** It starts as a link to RAM, but a folder made below it
lands on the internal storage (`/dev/emmc/user0`; VERIFIED 2026-12-25 with `df -n`).
Data goes to `/dev/shmem`. BB10 refuses to run programs from there, so the tools are
those of the installed Start Linux app ([BB10-APP.md](BB10-APP.md)).

> [!IMPORTANT]
> **CRITICAL BB10 `pathtrust` Rule:** Always run `/proc/boot/pathtrust "!<binary>"` **BEFORE** the first start of a new binary. If you execute it first, QNX caches `Operation not permitted` for that path until copied to a brand-new filename.

`$APP` below stands for `/apps/org.rainierlinux.startlinux.testDev__startlinuxc0c444c4/native`; write it out.

```bash
ssh bbq5 "/proc/boot/pathtrust '!$APP/pmem-object' && \
  /proc/boot/pathtrust '!$APP/tzwdt-state' && \
  /proc/boot/pathtrust '!$APP/handoff-loader'"
ssh bbq5 "cat > /dev/shmem/rainier-boot.bundle" < artifacts/rainier-sysadmin/bb10/rainier-boot.bundle
```

---

## 3. Reserve Preserved Memory & Export TrustZone Watchdog State

1. **Reserve `bb2droid_trace` (`0xbfefb000`, 512 KiB) and `bb2droid_park` (`0xbff7b000`, 4 KiB):**
   ```bash
   ssh bbq5 "$APP/pmem-object reserve bb2droid_trace 80000 && \
             $APP/pmem-object reserve bb2droid_park 1000"
   ```
2. **Export `bide-msm8x60`'s TrustZone watchdog state:**
   ```bash
   ssh bbq5 "$APP/tzwdt-state export /dev/shmem/rainier-tzwdt.state"
   ```
   Verify the output ends with **`TZWDT RESULT rc=0 EXPORTED token=MATCH`** and **`left_s > 60`**. (If `left_s < 60`, wait ~60 s for `bide`'s next stock pet and re-run `tzwdt-state export`.)

---

## 4. Launch Linux (RAM-Only Handoff)

**Tap the Power button on the handset** so BB10 lights the panel (the PPS `msg::wakeupDevice` message does not re-power the panel/LM3585 once BB10 has turned them off), then spin up the microSD rail (`SDCC3`) immediately before `handoff-loader`:

```bash
ssh bbq5 '(dd if=/dev/emmc/sd0 of=/dev/null bs=65536 count=4096 >/dev/null 2>&1 &) && \
  sleep 1 && \
  $APP/handoff-loader handoff \
    --min-left-s 60 \
    --blob /dev/shmem/rainier-boot.bundle \
    --pmem-base 0xbfefb000 \
    --park-base 0xbff7b000 \
    --tzwdt-state /dev/shmem/rainier-tzwdt.state'
```

Your SSH session will disconnect cleanly (`Connection reset`) as CPU0 jumps to Linux.

---

## 5. Connect to Live Linux (~7 seconds later)

1. A new **USB NCM Ethernet** adapter appears on the host (`172.16.42.1/24`):
   ```bash
   ssh root@172.16.42.1
   ```
2. Verify dual-core SMP, TrustZone watchdog petting, and Wi-Fi:
   ```bash
   uname -a
   nproc                                                # -> 2
   cat /sys/devices/platform/rainier-tz-wdt/stats       # -> state=petting ok=1+
   /usr/local/bin/wifi-up                               # brings up wlan0 (48 MHz)
   /usr/local/bin/start-desktop                         # launches 720x720 X11 + i3
   ```

---

## 6. Post-Mortem Debugging via `ramoops` (If a Kernel Ever Freezes)

Because `ramoops@bff3b000` lives inside BB10's `/preservedmem`, the entire Linux `dmesg` console buffer survives a hard reboot (hold Power ~10 s) back into BB10!

Before launching another handoff, upload `pmem-object` and dump the previous Linux console log from `0xbff57000`:

```bash
ssh bbq5 "$APP/pmem-object read pa:bff57000:6000 4800 1000"
```

This is exactly how we caught the 41-minute `rcu_preempt` stall / PM8922 unclaimed-IRQ storm (`pmirq 207`/`208`).

---

## 7. Q5 X11 + i3 Keyboard Cheat Sheet

| Shortcut | Action |
| --- | --- |
| **`Right aA` + key** | **`Ctrl` + key** (e.g. `Right aA + c` = `Ctrl+C`, `Right aA + d` = `Ctrl+D`) |
| **`Left aA` + key** | **`Shift` + key** |
| **`SYM` + `Backspace`** | **`Escape`** |
| **`SYM` + `Space`** | **`Tab`** |
| **`SYM` + `W/E/R/S/D/F/Z/X/C`** | Numbers **`1`–`9`** (`0` has its own key) |
| **`Alt + Enter`** | Open terminal (`xfce4-terminal --disable-server`, UTF-8) |
| **`Alt + Space`** | App launcher (`rofi`) |
| **`Vol+` / `Vol-`** | **Up / Down** arrow (`Left aA + Vol+/Vol-` = Page scroll up/down) |
| **`Middle` / `Alt + Middle`** | **Open new workspace** / **Close current workspace** |
| **Touchscreen Swipe L/R & U/D** | Fast cursor **Left/Right** / smooth **Scroll Up/Down** (quick tap = click) |
| **Power (short / hold 3 s)** | **0 ms screen + keyboard sleep/wake** / **Clean reboot to BB10** |
| **`Alt + p`** | Take 720×720 PNG screenshot → `/root/Pictures/q5-*.png` |
| **`Alt + s`** | Show on-screen Q5 shortcut cheat sheet (`q5-help`) |
| **`Alt + q`** | Close active window |
