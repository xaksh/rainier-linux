# Restarting into a new kernel from Linux (kexec)

`q5-kexec` starts a new kernel straight from the running one. BB10, its
watchdog wait and the tap on the Power button are only needed for the first
start after a reset. About 16 seconds from the command to SSH.

```bash
bash scripts/build-sysadmin-kernel.sh     # in WSL
bash scripts/kexec-q5.sh                  # copies kernel and modules, restarts
```

On the phone alone: `q5-kexec /root/zImage-dtb.kexec`. It keeps this boot's
command line; `--append "x=y"` adds to it, `--load-only` only checks and
loads. All programs are stopped first, so save open work.

The running kernel must have `CONFIG_KEXEC` (`/sys/kernel/kexec_loaded`
exists). The first such kernel goes through BB10 as before
(`scripts/fire-q5-handoff.sh`).

## What passes from one kernel to the next

| Item | How |
| --- | --- |
| TrustZone watchdog (480 s) | `rainier_tzwdt.c` pets once more, then writes counter and secret back into the Q20Z block of the park page, byte for byte as handoff-loader does. The next kernel reads and wipes it as usual. An ordinary reboot writes nothing back. |
| CPU1 | `rainier_smp.c` sends it back into handoff-loader's park stub, MMU and caches off. This is also CPU hotplug (`/sys/devices/system/cpu/cpu1/online`). |
| AP watchdog | `rainier_wdt.c` arms it for 55 s (`kexec_bite_s`) just before the jump; the next kernel disarms it in its first initcalls. |
| Screen | `rainier_fb.c` wakes a blanked panel and leaves the scanout on; the next kernel takes it over as from BB10. |
| DSP channel | `rainier_apr_tal.c` leaves it between two packets. |
| USB | patch 09 stops the controller, which would otherwise write into the next kernel's memory. |
| Memory | zImage-dtb at 0x92000000, ATAGs at 0x91ff9000 (command line only; the appended device tree has the banks). |

## Evidence

- VERIFIED on the phone, 2026-12-24 (kernel #13): CPU1 off/on 5 times; 7 of 7
  restarts, one with the panel blanked, one while sound was playing and one into
  a newly built kernel (#14) with an extra command line option. After each: TrustZone accepted the pets with the counter carried on, both CPUs,
  SSH over USB, the desktop running, Wi-Fi associated, playback and recording
  without an error.
- VERIFIED: the AP watchdog was armed across the jump (the next kernel found
  BARK = BITE = 0x1b8000) and disarmed.
- VERIFIED in QEMU (`scripts/qemu-kexec-test.sh`): 40 times CPU1 off/on and
  three restarts in a row with the real park stub and the Q5's memory map.
- One restart ended in BB10 (2026-12-28, kernel #33, VERIFIED from its log in ramoops): the
  Wi-Fi's SDIO host was probed before the card's, the card became `mmcblk1`, and
  `initramfs-ssh/init` waited in vain for `/dev/mmcblk0p2` and gave up, which panics. Both
  are probed at the same moment, so this could happen on any start of an older kernel. Since
  #34 the DTS fixes the numbers (`mmc0 = &sdcc3`, `mmc1 = &sdcc4`). VERIFIED: 4 of 4 restarts
  came back; in the first of them the Wi-Fi was again probed first and the card stayed `mmcblk0`.
- UNKNOWN: that a jump that hangs really ends in BB10. No jump has hung, and
  it was not provoked. Expected: 55 s by the AP watchdog, 480 s by TrustZone.
- UNKNOWN: the picture on the panel itself, as seen by eye after a restart.

## Known limits

- The PC may have no 172.16.42.x address on the USB network. `kexec-q5.sh` then uses the
  phone's IPv6 link-local address, which is new at each start.
- Taking Wi-Fi down could halt brcmfmac before kernel #31 ([WIFI.md](WIFI.md)).
  `q5-kexec` waits 3 s for it and goes on; the next boot resets the chip.
- The first Wi-Fi address can take minutes after a restart, as it already could
  after a start from BB10 (`wifi-up`).
- `--append` options stay for later restarts: `q5-kexec` reuses `/proc/cmdline`.
- Modules must match the kernel (`CONFIG_MODVERSIONS`). `kexec-q5.sh` copies
  them and keeps the old ones as `/lib/modules/7.3.8.previous`. It names modules that
  the new build does not have.
- The previous kernel's last messages, from the running system:
  `mount -t pstore pstore /mnt && cat /mnt/console-ramoops-0`.
