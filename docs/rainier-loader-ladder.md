# Rainier loader self-test ladder (design)

The QNX-side loader is the point-of-no-return step, so it gets bb2droid's
proven safety structure: a ladder of commands that each exercise one piece and
**return to QNX**, an ENTER/BACK log discipline for crash diagnosis, and a
hard write policy. bb2droid's loader README (reviewed, mirrored clone) is the
model: `--check` runs every check without masking anything; `--dry` runs the
real masked code — including CPU1 park and MMU off — but turns everything back
on and returns; single-piece commands (`info`, `irqoff`, `rally`, `cache`,
`flush`, `ttbr`, `mmucycle`) each exercise one piece and return; every masked
section writes an `ENTER` line before and a `BACK` line only if it returned,
so a missing BACK localises a hang to one section.

> **Status: design only.** `boot/launcher/qnx_loader.c` remains reference
> source, not built or run. The ladder is the plan for rebuilding it; every
> device step needs explicit operator approval per the session rules.

## The ladder

Each rung is one command, returns to QNX (except the last), and has a defined
failure verdict. Order matters: never run a rung whose predecessor has not
passed.

| Rung | Command | What it does | Writes | Returns? |
|---|---|---|---|---|
| 0 | *(host, done)* | ATAG builder + stub disassembly + QEMU boot of the device kernel | none | — |
| 1 | `check` | verify the identity hole (0x91000000) is free, RAM banks as expected, zImage size fits, park page free, TZ state readable — every check bb2droid runs, plus our address plan | none | yes |
| 2 | `stage` | map the 64 MiB window, load zImage to 0x92000000, build ATAGs at 0x90000100, copy the stub to 0x91000000, flush all three ranges, then read back and compare | our three pages only | yes |
| 3a | `irqoff` | mask interrupts (CPSID), verify, restore — proves the mask/restore pair in isolation | none | yes |
| 3b | `rally` | raise a timer interrupt, take it, verify the handler ran, mask, restore | none | yes |
| 3c | `ttbr` | build a level-1 table with the identity section for the stub, switch TTBR, switch back, verify | none | yes |
| 3d | `park1` | park CPU1 in the stub (MMU+D-cache off, WFI), then **release it back** — proves the park and the release word before the jump depends on it | park page only | yes |
| 4 | `dry` | the full masked sequence — stage, tzstate, AP pet, park, table switch, cache+MMU off — but every privileged write after the rehearsal point is replaced by nop (bb2droid's static check proves exactly this difference), then everything turns back on and returns | as `stage` | yes |
| 5 | `handoff` | the real thing: irreversible. See `rainier-launcher.md` "The execution step" | as staged | **no** |

### ENTER/BACK discipline

Every rung that masks interrupts writes `ENTER <rung>` to stdout and the sync
log before the masked section, and `BACK <rung>` after it returns. A missing
BACK with a live serial console localises the hang to that rung's masked code.
This is bb2droid's exact pattern and it is what makes a first-boot failure
diagnosable instead of mysterious.

### Write policy (mirrors bb2droid's `ow_rw_target_ok`)

The loader's writable physical mappings are limited by one policy function to:

1. the AP watchdog register block at 0x0208A000 (the single pet write before
   the jump — bb2droid's image has exactly one device register write),
2. the pages of this boot's reserved/parked memory (stage targets, park page,
   TZ state block),
3. nothing else. No flash, no boot areas, no calibration, no PMIC.

The PMIC watchdog needs **no** loader-side write: the kernel's `rainier_tft`
driver pets it ~1 s after the jump, inside the 53 s budget (see
`rainier-watchdog-service.md` §1). The TZ watchdog needs no loader-side PMIC
access either — only the state harvest (reads of bide/TZ process memory,
writes to our own park page).

### TZ state harvest (new rung content, folded into 4/5)

Before the masked section, the loader:

1. hashes `/proc/boot/bide-msm8x60` and `/proc/boot/trustzone-msm8x60`
   against the pinned profile (E35 values — already matching on this device);
2. reads the bide watchdog block (offset 0x18e74: path hash, counter, token
   buffer) and the trustzone SCM buffer pair (offset 0xc1ecu);
3. writes the Q20Z-style block (magic/version/sums/H/counter/tzbuf PA/period)
   0x400 bytes into the park page;
4. the kernel is told the park page via `rainier_park=0x<pa>` on the command
   line (our ATAG builder adds it).

Refusal rules carry over: hash mismatch → no harvest, no jump (the offsets
would not belong to this build); buffer outside QNX low RAM (window table
re-derived for R094) → no harvest.

## Prerequisites before rung 1 on the phone

- [ ] `qnx_loader.c` rebuilt as the ladder program, compiled on-device with
      the QNX toolchain, and reviewed (bb2droid's build produces a static-check
      report; we mirror the checks that matter: import allow list, masked
      sections make no calls, dry copy differs only by nops).
- [ ] GSBI9 serial capture ready so ENTER/BACK and the kernel trace are
      actually read (the launcher doc's existing gate).
- [ ] Charged battery + physical power-cycle access.
- [ ] Explicit, specific go per rung from the operator — rung 5 separately.

## What each rung proves about the live risk list

| Live risk (launcher doc) | Rung that de-risks it |
|---|---|
| identity map of 0x91000000 occupied | 1 (`check`) |
| CPU1 left in QNX → post-jump hang | 3d (`park1`) |
| cache/TLB state leaks into the kernel | 2 (`stage` flush + read-back), 4 (`dry`) |
| interrupt state wrong at entry | 3a/3b |
| translation table wrong | 3c (`ttbr`) |
| TZ watchdog resets ~580 s after last pet | harvest inside 4; kernel pet on device at first hand-off |
| PMIC watchdog resets ~53 s after last kick | kernel `rainier_tft` pet at `arch_initcall` (service doc §1) |
| AP watchdog bites during the jump | loader's single pet write + kernel takeover (E34) |