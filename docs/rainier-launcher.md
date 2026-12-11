# Rainier launcher: handing BB10/QNX off to Linux

This is the design for the BB10-side launcher that stops QNX and enters our
Linux kernel, mirroring bb2droid but pointed at the Rainier zImage. It is the
last piece before a first boot, and the one irreversible-in-the-moment step.

> **STOP — nothing here runs on the phone yet.** The transfer stub
> (`handoff_head.S`) and ATAG builder (`atag_build.c`) are built and tested in
> this repo. The QNX loader (`qnx_loader.c`) is reference source only: it is
> not compiled here and must not be copied to the phone or run until there is
> an explicit, specific go for exactly this step. See "The execution step" and
> "Recovery" below.

## Pieces

| File | Runs where | Status |
|---|---|---|
| `boot/launcher/atag_build.c` | host + on-target | built, `boot/tests/test_atag_list.py` passes |
| `boot/launcher/handoff_head.S` | bare metal (CPU0, MMU off) | cross-assembled + disassembly verified |
| `boot/launcher/qnx_loader.c` | BB10/QNX as root | reference source, **not built/run** |
| `artifacts/rainier-device/zImage-dtb` | placed in RAM, run by the stub | built, QEMU-validated kernel |

## Physical memory layout at hand-off

From `docs/memory-map.md` and the live R094 map (`docs/q5-root-findings.md`).
Every address below is in a usable sysram bank, clear of firmware carve-outs.

```
0x90000000  RAM bank 0 base (753 MiB usable, ends 0xBF0FFFFF)
0x90000100  ATAG list        (96 bytes; also the decompressor's fallback addr)
0x91000000  transfer stub    (identity-mapped scratch page, VA == PA)
0x92000000  zImage-dtb       (zImage + appended R094 boot DTB)
0xC0000000  RAM bank 1 base (1024 MiB)
0xBF1F7000  preserved-memory (14 MiB; untouched -- hand-off trace/park page)
```

The zImage self-relocates and decompresses, so 0x92000000 only needs to hold
the compressed image plus headroom; the decompressor places the final kernel
itself (TEXT_OFFSET above a bank base).

## Register contract (what the stub guarantees the zImage)

Per `Documentation/arm/booting.rst`, verified in the stub's disassembly:

- CPU in **ARM SVC** mode, **IRQ + FIQ masked** (`cpsid if, #0x13`).
- **MMU off, D-cache off, I-cache off, branch prediction off** (SCTLR bits
  M/C/I/Z cleared), then I-cache / BTB / TLB invalidated with `dsb;isb`.
- `r0 = 0`.
- `r1 = 0` — the machine id is a don't-care here because the zImage carries an
  **appended DTB** (`CONFIG_ARM_APPENDED_DTB`); the kernel selects the machine
  from the DTB, not from r1.
- `r2 = 0x90000100` — the ATAG list. `CONFIG_ARM_ATAG_DTB_COMPAT` folds its
  memory + command line into the appended DTB. The ATAG values are built to
  agree with the DTB, so either source yields the same result.

## The hand-off sequence (what `qnx_loader.c` does)

1. **Map** the 64 MiB physical window at 0x90000000 (`mmap`, `MAP_PHYS`, root).
2. **Load** `zImage-dtb` to 0x92000000.
3. **Build** the ATAG list at 0x90000100 (`rainier_build_atags`).
4. **Copy** the transfer stub to the identity-mapped page at 0x91000000. The
   identity map (VA == PA) matters: the stub turns the MMU off, and the
   instructions after that fetch physical addresses, so it must already be
   running where VA == PA.
5. **Clean the D-cache** for the zImage, ATAG and stub ranges, so the stub
   (which disables the cache) sees them in RAM.
6. **Park CPU1** so it is not executing QNX when Linux cold-boots the secondary
   via `qcom,kpss-acc-v1`. (Device-specific; the main cause of a post-jump
   hang if skipped.)
7. **Mask interrupts** and **branch to 0x91000000** (the stub). The stub drops
   the MMU and enters the zImage. Control never returns to QNX.

## Watchdogs

The AP (kpss) watchdog is handled by the kernel itself at `early_initcall`
(`kernel/rainier_wdt.c`), not by the launcher — see
`docs/rainier-watchdog-takeover.md`. The launcher does not need to pet it; it
just needs to reach the kernel fast, which it does (the jump is immediate and
the kernel disables the AP watchdog at t ≈ 0.05 s). The PMIC and TrustZone
watchdogs are **no longer open questions**: both mechanisms are fully
documented and designed (`docs/rainier-watchdog-service.md`, E38/E39) — the
kernel pets the PMIC watchdog ~1 s after the jump (53 s budget) and takes over
the TZ pets from a state block the loader harvests into the park page (480 s
period, 577–600 s deadline). The loader's own watchdog contact is one AP-wdt
pet write before the jump.

## The self-test ladder

The loader is rebuilt as a ladder of commands that each return to QNX —
`check`, `stage`, single-piece steps (`irqoff`, `rally`, `ttbr`, `park1`), a
full `dry` rehearsal, and only then `handoff` — with ENTER/BACK logging and a
strict write policy. Design: `docs/rainier-loader-ladder.md`. No device step
before rung 1 passes and the operator approves each rung.

## The execution step (point of no return)

Step 7 is the irreversible-in-the-moment action: it stops QNX and jumps into
our kernel. Before it runs, QNX is live and the phone is normal. After it runs,
one of three things happens:

- **Linux comes up.** Early output appears on the GSBI9 serial console (the
  verified 7.3728 MHz one; see `docs/emulator.md` / capture plan). Best case.
- **Linux fails early** (wrong console, a driver touches dead hardware, memory
  wrong). The phone hangs or faults with no display. No permanent change was
  made to storage or firmware.
- **The phone resets.** A watchdog we did not handle (PMIC/TZ) bit, or the jump
  state was wrong.

## Recovery

Nothing in this path writes firmware, bootloader, or storage — it is a RAM-only
kexec-style jump from a running OS. So recovery is a **power cycle**: hold power
(or pull/reinsert the battery if it does not respond) and the phone cold-boots
straight back into stock BB10, because BB10's own boot chain on flash is
untouched. There is no flashing and no modified boot image to undo.

The real risks to be clear-eyed about before any live attempt are (a) a hard
hang that needs a battery pull, and (b) the unhandled PMIC/TZ watchdogs. Those
are operational annoyances, not bricks: the stock boot chain is never altered.

## What must be true before a first live attempt

- [ ] Explicit, specific go for the execution step from the operator.
- [ ] `qnx_loader.c` built on-device with the QNX toolchain and reviewed.
- [ ] The identity-map hole (0x91000000) confirmed free on this build.
- [ ] CPU1 parking implemented and confirmed (step 6).
- [ ] GSBI9 serial capture ready so the first boot is actually read.
- [ ] A charged battery and physical access to power-cycle.
