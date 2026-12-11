# bb2droid hand-off analysis for Rainier

Offline reading of the public bb2droid source and docs, pinned at `d82253ba7e405b5201151f72a381bdc7f41897c3`. The question: how its BB10→Linux hand-off works, what it loads and where, whether a custom Linux kernel could take the place of its Android kernel, and what would differ on the Q5. No device was touched; this is source analysis only. [Upstream architecture](https://github.com/meowingwhitey/bb2droid/blob/d82253ba7e405b5201151f72a381bdc7f41897c3/docs/architecture.md), [porting checklist](https://github.com/meowingwhitey/bb2droid/blob/d82253ba7e405b5201151f72a381bdc7f41897c3/docs/porting.md)

> **Status note (E31/E35/E36, 2026-12-08):** the firmware-version-mismatch concern below no longer applies to the TZ component — the operator's rooting procedure upgraded the handset to 10.3.3.3216 (verified live, E36), whose `bide-msm8x60`/`trustzone-msm8x60` are bit-identical to the profiled Classic 3216 binaries (E35/E31). Model-scope items (autostart host app, panel, pins, keyboard) still stand.

## The important finding: the hand-off is kernel-agnostic, the board port is not

bb2droid does **not** replace or modify the stock boot chain. Nothing is flashed. BB10 boots normally; then a root program under QNX moves the CPU to a Linux kernel already placed in RAM, and a reset brings BB10 back. The payload enters the kernel exactly as a bootloader would: `r0=0`, machine id in `r1`, ATAG pointer in `r2`. That is the standard 32-bit ARM boot contract, so the mechanism carries any ARM `zImage`, not only their Android 3.4 kernel. The Android payload sits in the bundle as an ordinary `zImage` at a fixed address; a Rainier kernel could occupy that slot. [Payload entry](https://github.com/meowingwhitey/bb2droid/blob/d82253ba7e405b5201151f72a381bdc7f41897c3/docs/architecture.md)

The value is not the plumbing, which is generic. The value is that bb2droid demonstrates, on a near-identical SoC, the hard parts a stock Q5 has never shown: that BB10 can be left for Linux at all, that the three watchdogs can be kept alive across the transition, that the second core can be parked and released, and that Linux can run on hardware no bootloader prepared. These are Rainier's open M5/M6 items, answered on a sibling device.

## How the hand-off works, stage by stage

1. **Autostart + boot chooser (BB10 user space, root).** A rooted BB10 runs an add-on chain. A shared-library hook rides inside one stock app to start that chain without a tap. A shell-script "boot chooser" decides, each boot, between BB10 and Android, checks SHA-256 of every tool and the boot bundle, the card's disk signature and the battery, and shows a dialog. Until `armed=1` every run is a rehearsal.
2. **Prepare.** Reserve two named objects in BB10's 14 MiB preserved-memory region (survives a warm reset): `bb2droid_trace` (log/RAM-console) and `bb2droid_park` (parked-core stub + TrustZone state). Run loader self-tests and a dry run that actually parks CPU1 and cycles the MMU, then returns to QNX. Pause the PMIC watchdog, wake the screen, start a card read so its rails stay on.
3. **Loader (`bb10/loader`, root under QNX).** Validates the bundle against this boot's reservations and a deny list; builds a contiguous buffer and an L1 page table with an identity-mapped trampoline; parks CPU1 into the stub; on CPU0 flushes and disables the D-cache, turns the MMU off, jumps to the payload. Every masked-interrupt instruction is in one asm file, and the build disassembles the image and fails unless privileged writes appear only in the masked sections.
4. **Payload (`bb10/payload`, bare metal, MMU off).** A few-KB position-independent flat binary. Keeps petting the AP watchdog, copies the kernel, ATAG list and ramdisk to their addresses, verifies, and jumps to the kernel. Every writable address is checked three times (host, loader, payload deny table); device registers, modem/other-processor shared memory, TrustZone and BB10 reset records are all refused.
5. **Kernel.** Linux 3.4.113 (LineageOS `android_kernel_sony_msm8x60`) plus a Classic board patch series. It uses only the two ATAG RAM banks, takes over the three watchdogs, releases the parked core, keeps a RAM console in preserved memory, takes the display as BB10 left it, reads the card on BB10's rails, and holds a wakelock (no suspend path).

### What is loaded, and where (Q20)

| Part | Load address | Notes |
| --- | --- | --- |
| ATAG list (boot parameters) | `0x90000100` | `PHYS_OFFSET + 0x100`; memory banks, cmdline, ramdisk pos |
| Kernel `zImage` | `0x92000000` | the slot a Rainier kernel would occupy |
| Android ramdisk | `0x93000000` | optional, via `ATAG_INITRD2` |
| `bb2droid_trace` object | `0xBFEFB000` | RAM console + breadcrumb page live here |

Memory given to Linux is two banks: **753 MiB at `0x90000000`** and **1024 MiB at `0xC0000000`**. Everything below `0x90000000` (SMEM, BB10 boot image, modem/Q6, LPASS, TrustZone, EFS) is kept.

## Can a custom Linux kernel drop into the payload slot?

Mechanically yes; in practice it needs real work, in rising order of difficulty:

1. **Boot protocol.** The payload speaks ATAG, not device tree. Rainier's 7.3.8 kernel is DT-only on ARM. Options: build with `CONFIG_ARM_APPENDED_DTB` (and usually `ARM_ATAG_DTB_COMPAT`, which rewrites the ATAG memory/cmdline into the appended DTB at `0x100`), or have the payload pass a DTB pointer instead of an ATAG list. This is a known pattern but is the first thing to solve. Their 3.4 Android kernel sidesteps it by being an ATAG/board-file kernel.
2. **Machine compatibility.** An ATAG kernel must match the machine id in `r1`; a DT kernel must match on `compatible`. Either way a Rainier board identity is needed, which the [R094 DTS](../kernel/qcom-msm8960-rainier-r094.dts) begins.
3. **"No bootloader" board code.** The kernel starts on hardware in whatever state BB10 left it — clocks, rails, pins not set up for Linux. bb2droid's board code is written to *take over* rather than *initialise*, and holds a wakelock because the SoC's suspend path needs firmware interfaces the board never set up. A mainline-style 7.3.8 kernel that assumes it can bring clocks/regulators up from reset may fault. This is the deepest dependency and argues for reading their board patches closely before expecting 7.3.8 to survive the same entry.
4. **Watchdogs.** Whatever kernel runs must service the AP, PMIC and TrustZone watchdogs within seconds, or the phone resets. The TZ watchdog needs tokens recomputed from stock-executable state. A first Rainier kernel would need equivalents of their `q20_wdt/q20_tft/q20_tz` takeover code or it resets in under a minute (PMIC) to ten minutes (TZ).

A sane first target mirrors their `q20_defconfig`: a minimal kernel that only proves the hand-off, reaches user space, logs to the RAM console and resets back — no storage/display/radio. That isolates the entry contract and watchdog takeover from all peripheral work.

## Q20 vs Q5 differences for the hand-off

The SoC is the same MSM8960 family, which is why so much carries over, but several values are per-device or per-firmware and **cannot be copied from the Classic**. bb2droid's own porting guide says as much and ships device headers that fail-closed until filled.

**Strong "mostly identical" signal (offline cross-check).** bb2droid's Q20 memory map places the BB10 startup image at `0x8029eac4`. Rainier's independently decoded Q5 (10.3.2.2639) startup header loads at `0x8029ca44` — within ~10 KB. The low-memory layout (SMEM at `0x80000000`, boot records, startup image just above `0x80200000`) lines up. This supports the Q20 map as a strong *hypothesis* source for Q5, consistent with the ChatGPT comparison, but see the RAM caveat below.

| Area | Scope | Q5 status |
| --- | --- | --- |
| Timer + watchdog block address | SoC family | Likely shared (same MSM8960); confirm offline against the downstream headers |
| RAM banks given to Linux (`0x90000000` 753 MiB, `0xC0000000` 1024 MiB) | **Device** | The Q5 is 2 GB like the Classic, but bank sizes/splits are read from the memory controller at boot (see Rainier's RAM sketch). **Must be measured on the Q5**, not copied. |
| Preserved-memory region address/size (`0xBF1F6000`+, 14 MiB) | Device, one firmware | Unknown on R094; `pmem-object` must report it live |
| First free preserved-memory object address | Firmware + boot | Always use what `pmem-object reserve` prints; never a constant |
| Stock AP/PMIC watchdog timeouts + pause command | Firmware / board | Unknown on R094 |
| **TrustZone watchdog profile** (stock exe hashes, state offsets, pet period, SCM windows) | **Firmware build** | Hardest part. R094 10.3.2.2639 ≠ Classic 10.3.3.3216, so the Classic profile is invalid. Needs its own study. |
| Autostart host app + invocation | Firmware (+ root tool) | Different stock apps on the Q5; must be re-identified |
| Pins, regulators, clocks, panel, keyboard matrix, sensors | Device (± hw revision) | All unknown on R094; the 720×720 Q5 panel and the Q5 keyboard differ from the Classic |
| Kernel/ATAG/ramdisk load addresses | Device (follow the RAM map) | Follow from the Q5 RAM map once measured |
| microSD controller/rails/card-detect | Device | Classic uses SDCC3; Q5 assignment unknown |

**Firmware-version mismatch matters most.** The Classic port is pinned to BB10 10.3.3.3216; the operator's Q5 runs 10.3.2.2639. Everything TrustZone-related and every "stock command/process" assumption is tied to the firmware build, so even a perfect hardware match would still need a Q5/2639 profile built from scratch.

## What this changes for Rainier

- The BB10→Linux door is a **known-working design on a near-identical SoC**, not an unsolved problem. That lifts the biggest unknown behind M5/M6 from "is it possible" to "reproduce it for R094/2639."
- It does **not** remove the prerequisites: root on the Q5, a measured Q5 RAM map, a Q5 preserved-memory region, a Q5/2639 TrustZone profile, and board code that takes over (not initialises) the hardware. Each is the operator's own offline measurement on their phone, with recovery in place first — outside this standalone engineering thread.
- Concrete offline next steps that need no device: (a) read bb2droid's Classic board patches to list exactly which clocks/rails/pins the kernel assumes BB10 left configured, and check each against the R094 evidence; (b) decide Rainier's boot-protocol path (appended DTB + ATAG-compat vs a DTB-passing payload) and prove it in QEMU; (c) fold the Q20 memory map into the RAM sketch as a labelled hypothesis to be confirmed, never as fact.

## Licence / provenance note

The repo is Apache-2.0 for its own code, GPL-2.0-only for the kernel patches. No bb2droid source was copied into Rainier; this is analysis of public material. If any upstream code is later reused, preserve its SPDX and notices per their `LICENSES/` and `CONTRIBUTING.md`.
