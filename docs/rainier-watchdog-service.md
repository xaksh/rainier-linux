# PMIC and TrustZone watchdog service on Rainier (design)

The AP watchdog is handled (`kernel/rainier_wdt.c`, E34). This document is the
design for the other two watchdogs that outlive QNX at hand-off, now that both
mechanisms are fully documented from reviewed sources — no external questions
are outstanding.

> **Status: design only.** Nothing here is built or run on the phone. The
> kernel-side drivers and the loader harvest step are the next work packages,
> gated by the loader ladder in `docs/rainier-loader-ladder.md` and the
> explicit-go rule for the live hand-off.

## 1. PMIC "TFT/thermal" watchdog — SSBI register 0x2B1

### Mechanism (VERIFIED, from reviewed sources)

- **What it is:** a watchdog inside the PM8922, one SSBI register, `0x2B1`.
  bb2droid's kernel patch 0012 documents the full layout and behaviour,
  device-tested on the Classic: bit 7 enable, bit 6 mode (BB10 runs 1),
  bit 4 force (BB10 never writes it), bits 3:2 delay (BB10: 1), bits 1:0
  pet (BB10: 2). bb2droid's `physmem-read pmicwd` decodes the same register
  with the same fields.
- **Stock behaviour:** BB10's `watchdog` daemon runs it as **0xC6** and kicks
  it **every 40 s** with a *masked write of 2 to bits 1:0* — the write itself
  is the kick (read-modify-write, like `pmic_ssbi_WriteByteMask`). Confirmed
  independently by the captured QNX binary strings: the daemon links
  `libpmic_lib.so` (`pm_smbc_pet_tft_wdog`, `pm_smbc_enable_tft_watchdog`,
  `pm_smbc_set_tft_wdog_delay`) and writes `/dev/spmi` to kick/disable/enable.
- **If nobody kicks it:** the PMIC resets the phone **53–54 s** after the last
  kick (bb2droid, device-observed, PMIC reset reason 0x565).
- **E32 reinterpretation:** our 2026-12-08 hang→reset showed ssh dying at
  T+120 s and the phone returning healthy at ~T+2 min. A 53–54 s bite after
  the bus froze (which also stopped the daemon's SSBI kicks) plus a ~30–60 s
  cold boot fits that observation. The earlier "armed 0x2B1 is the likely
  source (INFERRED)" is now **strongly supported** — the observed timeline
  matches the documented bite window; the resetcause word still identifies
  nothing directly on this build.
- **Our register state:** live read 2026-12-08 (E26): `0x2B1` = `0xC6` —
  enabled, mode 1, delay 1, pet field 2 — the same value bb2droid expects.
  `0x0E8` = `0x0A` (PM8922, E23), so the model guard passes on our handset.
- **If off, arming order (BB10's daemon, per patch 0012):** delay=1, pet=2,
  mode=0, enable=1, mode=1 (0x46 → 0xC6). We inherit it enabled, so the
  arming path is a fallback only.

### Port plan (our tree, mainline 7.3.8)

- **Bus:** the PMIC arbiter is plain MMIO at `0x00500000` on MSM8960 (no
  clock, no remote lock — bb2droid's note, consistent with the mainline DT).
  VERIFIED in the pinned tree: `qcom-msm8960.dtsi` already carries
  `ssbi@500000` with `compatible = "qcom,ssbi"` and
  `qcom,controller-type = "pmic-arbiter"`, and mainline has
  `drivers/mfd/ssbi.c`. The node is not enabled in our R094 tree (storage
  nodes are all disabled by contract; the ssbi node's status must be checked
  when the driver is written — enabling it is a device-DT change, reviewed).
- **Driver:** a `rainier_tft` board driver mirroring bb2droid's `board-q20-tft.c`
  design (reviewed): modes `leave` (default — read and log only), `pet` (kick
  now and every 20 s), `off` (clear enable), `none` (do not register the bus).
  Writes refused unless `0x0E8` reads `0x0A`. Only `0x2B1` is ever written;
  `0x002`/`0x0E8` read once. `arch_initcall` — the first kick lands well
  inside the 53 s window.
- **First-boot default:** `leave` + the loader's own behaviour. bb2droid needs
  no QNX-side pause: the kernel's first kick arrives ~1 s after the jump,
  inside the 53 s budget. We inherit that; a loader-side pause is unnecessary
  complexity (and the loader's write policy should stay minimal — see the
  ladder doc).

## 2. TrustZone watchdog — bide's 480 s pet

### Mechanism (VERIFIED, from the mirrored bb2droid source)

- **What it is:** BB10's integrity daemon `bide-msm8x60` registers with
  TrustZone at boot and pets every **480 s**; TrustZone resets the phone
  **577–600 s** after the last pet and the watchdog **cannot be switched
  off** (patch 0020, device-observed on the Classic).
- **The pet:** `token = SHA-256(LE32(counter) || H)` where H is a 32-byte
  secret from bide's RAM; the stock manager writes the stock **0x44-byte**
  command into the stock manager's **own 64 KiB SCM buffer** (mapped uncached,
  outside the kernel's memory), followed by the **stock smc** (r0=1,
  r1=stack address, r2=buffer, repeated while r0==1). `scm_call()` is *not*
  used — different header, different address; TZ has only been seen to accept
  the stock shape. The loader's bare-metal payload pets the same way (r0=0
  path) and the phone outlives the old deadline (device-verified on Classic).
- **State harvest (QNX side, pre-jump):** the profile header pins where state
  lives inside the stock executables: bide's watchdog block at `0x18e74`
  (hashed path 0x100 B, then counter at `+0x100`, then token buffer at
  `+0x104`, 32 B), the SCM buffer's virtual+physical pair at
  `0xc1ecu` in `trustzone-msm8x60`, pet command id `0x0003F840` (service 254,
  command 0x40). bb2droid's `tzwdt-state` tool hashes both executables first
  and refuses if either differs from the profile.
- **Hand-off format:** the loader leaves a "Q20Z"-style block (magic,
  version, sums, H, counter, tzbuf PA, period/left-ms, bide pid) 0x400 bytes
  into CPU1's park page; the kernel is told the page with a command-line
  argument, reads the block at `arch_initcall`, **wipes H from the page
  immediately**, maps the buffer uncached.
- **Kernel side:** first pet as soon as SHA-256 is registered
  (`device_initcall_sync`), then every **240 s** from a timer pinned to CPU0
  (the stock manager binds CPU0; TZ answers "interrupted" r0=1 when it wants
  the normal world to take an interrupt first). Safety rule: if the next pet
  would come more than 540 s after the last accepted one, send at 540 s, then
  every 10 s. Counter increments before each pet and is never taken back
  (as in bide); with no smc issued at all (SHA failure, read-back mismatch)
  the counter stays. H and tokens are never printed.

### Why this applies to our handset unchanged

E35: the handset's live `/proc/boot/bide-msm8x60` and
`trustzone-msm8x60` are **bit-identical** to the Classic 3216 profile — the
same files the profile header hashes. Every offset, the SCM id and the token
derivation therefore carry over **as-is**; the tool's safety catch (hash
match) is already satisfied on this device. What remains genuinely Q5-specific
is only what is harvested **at runtime**: this boot's counter, H and the SCM
buffer physical address (bb2droid's driver refuses buffers outside QNX's low
system-RAM windows — the window table is Classic-specific and must be re-derived
for R094 from the live map, not copied).

### Port plan (our tree)

1. **Harvest tool (QNX side):** a `rainier-tzstate` export in the loader —
   hashes both executables against the pinned profile (values already in
   `docs`/E35), reads the bide block + TZ buffer pair, writes the Q20Z-style
   block into our park page. Same design as bb2droid's; new codebase.
2. **Kernel driver `rainier_tz`:** mirrors `board-q20-tzwdt.c` + `q20_tz_proto.h`
   + `q20-tz-smc.S`: block read + H wipe at `arch_initcall`, SHA-256 token,
   stock command shape + stock smc, CPU0-pinned 240 s timer, 540 s/10 s safety
   rule, `rainier_tz=pet|off` + `rainier_park=0x<pa>` command line. Needs
   `CRYPTO`/`CRYPTO_SHA256` in the device fragment (not currently set) and the
   `.arch_extension sec` assembler for the smc stub.
3. **Device verification:** TZ acceptance of our pet on the Q5 is proven only
   by the first live hand-off (bb2droid proved it on the Classic). Until then
   the design is VERIFIED-as-documented, device-UNKNOWN.

## 3. What stays open

| Item | Scope | Closure |
|---|---|---|
| SSBI node status in our R094 DT + `drivers/mfd/ssbi.c` suitability on MSM8960 | kernel port | code + QEMU/offline test |
| QNX low-RAM window table for the tzbuf guard | kernel port | re-derive from the live R094 map |
| TZ acceptance of the stock-shape pet on Q5 | device | first live hand-off (gated) |
| 0x2B1 pet driver on device | device | first live hand-off (gated) |
| E32 reset source pinned to 0x2B1 by reset reason | device | stock `0x565` reason readable post-reset if the build exposes it (E32 saw word 0) |