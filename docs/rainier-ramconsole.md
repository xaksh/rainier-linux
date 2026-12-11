# Capturing the first boot without serial: ramoops persistent RAM console

Reading the first boot does **not** require a UART cable. The kernel writes its
console and dmesg into a fixed region of RAM (ramoops/pstore); that region
survives a **warm reset**, so after the phone resets back to BB10 the whole
Linux boot log is still sitting in RAM and can be read out. This is how
bb2droid captures its boot, and it is now wired into the Rainier device kernel.

## How it works

- `CONFIG_PSTORE` + `CONFIG_PSTORE_RAM` + `CONFIG_PSTORE_CONSOLE` (in
  `rainier-device.fragment`) register a ramoops backend.
- A `ramoops` reserved-memory node in the first-boot DTB
  (`qcom-msm8960-rainier-r094-boot.dts`) gives it a region. Current default:
  **`0xBF000000`, 1 MiB** — 512 KiB rolling console, 32 KiB dmesg/panic
  records, 32 KiB `/dev/pmsg0`, ECC on.
- From the first kernel instruction, every console line is mirrored into that
  region (`printk: legacy console [ramoops-1] enabled`).
- On the next boot the kernel surfaces the previous boot's text through
  `/sys/fs/pstore/console-ramoops-0`.

## Proven end to end (QEMU)

`boot/tests/qemu_rainier_pstore.py` boots the real device kernel, writes a
unique marker, triggers a **warm reset**, and on the second boot recovers that
marker from the RAM console — PASS. QEMU preserves guest RAM across a guest
reset, which mirrors a warm reset on the handset. The registration itself
(`ramoops: using 0x100000@0xbf000000, ecc: 16`) is also checked.

## The one real limit: warm reset vs battery-pull

RAM keeps its contents across a **warm reset** (watchdog bite, `panic` that
resets, a `reboot`) because power is never removed. It does **not** survive a
**cold battery-pull** — DRAM loses state without power. So:

- If the first boot **resets itself** (panic, or a watchdog bite), the log is
  preserved and recoverable. Good.
- If the first boot **hangs** and you have to pull the battery, the log is lost.

### Consequence for the watchdog choice (ties into `rainier-watchdog-takeover.md`)

The AP-watchdog hook defaults to **disabling** the watchdog, which avoids a
reset — but that means a hang needs a battery-pull and loses the log. For the
**capture-first** strategy, do the opposite on the first boots:

- Boot with **`rainier.wdt=pet`** (keep the AP watchdog armed and merely pet it
  once) **or** add **`panic=<seconds>`** / `panic=-1`-to-reset, so a failure
  becomes a *warm reset* that preserves the ramoops log instead of a dead hang.
- Once things boot reliably, switch back to `rainier.wdt=off`.

This is the non-obvious bit: to *capture* a failure you want it to reset, not
hang.

## Reading the log back from BB10

After the warm reset, BB10 is running again and the log is in RAM at the
ramoops address. Two ways to retrieve it:

1. **BB10 `pmem-object`** (preferred, no new binary): if the ramoops region is
   placed inside a BB10 preserved-memory object (see below), BB10's own
   preserved-memory tooling can read that object's bytes out to a file.
2. **A tiny QNX root reader** (built with the same QNX SDK as the loader): a few
   lines that `mmap_device_memory` the ramoops physical address and write it to
   a file. This can be a "readback" mode of the launcher's loader, so it needs
   no toolchain beyond what the loader already needs.

Either way you then feed the raw region to any ramoops parser (or just
`strings`) to read the console text.

## Device placement (before a live attempt)

`0xBF000000` is the validate-everywhere default (top of RAM bank 0, also valid
in the QEMU map). On the handset, move the region to the **BB10
pmem-object-reserved preserved-memory block** (~`0xBF1F7000` on the Classic,
**to be confirmed on R094 via `pmem-object`**) so BB10 is guaranteed not to
reuse those bytes across the reset. The launcher can pass the reserved address;
update the `ramoops` node's `reg` to match what `pmem-object reserve` reports.

## Net effect

- **No serial cable needed** for capture — this removes the hardware step.
- It does **not** remove the need for the QNX toolchain to build the loader
  (and the small readback tool); that is still the gating prerequisite.
- First-boot plan: `rainier.wdt=pet` (so failures warm-reset), let it run,
  reset back to BB10, read the ramoops region, read the boot log.
