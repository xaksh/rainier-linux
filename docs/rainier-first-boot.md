# Rainier first boot: staged bundle and serial capture plan

This is the checklist bundle for a first boot attempt and how its output is
read. The pieces are built and in `artifacts/rainier-device/`; the hand-off
itself is **not** performed (see `docs/rainier-launcher.md`).

## The staged bundle (`artifacts/rainier-device/`)

| File | What it is | Where it goes at hand-off |
|---|---|---|
| `zImage-dtb` | Linux 7.3.8 zImage + appended R094 first-boot DTB | copied to phys **0x92000000** |
| `atags.bin` | ATAG list (CORE, two MEM banks, cmdline, NONE) | copied to phys **0x90000100** |
| `handoff_head.bin` | 84-byte bare-metal transfer stub (raw, PIC) | copied to the identity page **0x91000000** |
| `qnx_loader.c.ref` | QNX root loader reference source (NOT built here) | compiled on-device, run as root |
| `probe-initramfs.cpio.gz` | static-PID1 probe rootfs (for QEMU; optional on device) | — |
| `qcom-msm8960-rainier-r094-boot.dtb` | the standalone first-boot DTB | (already inside `zImage-dtb`) |
| `linux.config`, `sources.env`, `SHA256SUMS` | provenance | — |

Everything in the table is reproduced by:

```
scripts/build-rainier-kernel.sh device   # zImage, zImage-dtb, DTB, initramfs
scripts/build-launcher.sh                 # handoff_head.bin, atags.bin, loader ref
```

Validated by `boot/tests/qemu_rainier_appended_dtb.py` (boot bridge + kernel),
`boot/tests/test_atag_list.py` (ATAG list), and
`tests/test_r094_dts.py` (DT, incl. the watchdog node contract).

## Console: where the boot output comes out

The kernel's console is **GSBI9 UARTDM at 0x1a140000, 115200 8N1**, the stock
BB10 default route, with the input clock **VERIFIED at 7.3728 MHz**
(`docs/q5-root-findings.md`). The first-boot DTB sets `/chosen` to
`earlycon`, and the kernel is built with the `msm_serial_dm` earlycon, which
writes straight to the already-running UART (no clock reprogramming). So from
the first kernel instruction, output goes to GSBI9.

### Reading GSBI9 physically — the open hardware question

The one thing not yet pinned down is **physical access** to GSBI9's TX/RX on
R094 (the pin routing is UNKNOWN; see `docs/peripherals.md`). Options, in order
of likelihood:

1. **GSBI9 test points / debug connector.** The stock console is GSBI9, so the
   factory debug path exists; it needs the R094 test-point map or a service
   cable. This is the primary target and matches the verified console.
2. **GSBI8 USB-ID debug route (fallback).** BB10 exposes a transmit debug UART
   on GSBI8 at 0x1a040000 over the micro-USB ID pin
   (`DCONF_USB_ID_GSBI_BASE`, VERIFIED offline). If GSBI9 is not physically
   reachable but GSBI8-over-USB-ID is, switch the console with a one-line DTB
   change: set `/chosen/stdout-path = "serial1:115200n8"` and enable
   `&gsbi8_serial` in `qcom-msm8960-rainier-r094-boot.dts`, rebuild. A UART
   cable on the USB-ID pin (3.3 V TTL) then captures it.

Either way the capture side is the same: a 3.3 V USB-TTL adapter at
**115200 8N1**, logging to a file (e.g. `screen /dev/ttyUSB0 115200`,
`minicom`, or `cat /dev/ttyUSB0 | tee first-boot.log`).

### What a good first boot looks like on the wire

The earliest lines prove how far we got (compare against the QEMU transcripts in
`artifacts/rainier-device/serial-*.log`):

```
Booting Linux on physical CPU 0x0
Linux version 7.3.8 ...
earlycon ...                      <- GSBI9 earlycon is alive
OF: fdt: Machine model: BlackBerry Q5 SQR100-3 (Rainier HSPA, R094)
rainier-wdt: AP watchdog entry state EN=0x.. STS=0x..   <- is the AP wdt armed?
rainier-wdt: AP watchdog disabled for bring-up
Memory: ... available                                   <- RAM map accepted
```

- No output at all → GSBI9 not physically wired as assumed (try the GSBI8
  fallback) or the hand-off state was wrong.
- Output stops right after `earlycon` → console works but the kernel faults
  early; the last line localises it.
- Reaches `rainier-wdt:` → the stub, appended DTB, console and memory are all
  working; now it is ordinary kernel bring-up.
- Reset at a fixed interval after good early output → unhandled PMIC/TZ
  watchdog (`docs/rainier-watchdog-takeover.md`).

## Capture rehearsal (safe, no hand-off)

Before any live attempt, the capture chain can be rehearsed with zero risk:
connect the USB-TTL adapter and confirm you can read **stock BB10's own** boot
or console chatter on the chosen UART at 115200. If stock BB10 prints there,
the same wire will carry our kernel's output. This proves the capture path
without touching the hand-off at all.
