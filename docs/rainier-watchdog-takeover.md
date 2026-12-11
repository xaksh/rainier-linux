# Watchdog takeover on hand-off (BlackBerry Q5, R094)

The Rainier first-boot kernel is **not** cold-booted. A bare-metal launcher
stops BB10/QNX and jumps into our zImage (see `rainier-handoff-kernel.md`). At
that instant, any watchdog QNX had armed is still running and nobody is
servicing it. If one bites before we take over, the SoC resets and we never see
the boot. There are three candidate watchdogs on an MSM8960 phone; they are not
equal, and only one is cleanly reachable from where our kernel starts.

## 1. AP (Krait / APCS) watchdog — HANDLED (addressing corrected 2026-12-08, E34)

- **Where:** the DT node `timer@200a000`, inherited from mainline
  `qcom-msm8960.dtsi` (compatible `"qcom,kpss-wdt-msm8960", "qcom,kpss-timer",
  "qcom,msm-timer"`), carries `cpu-offset = <0x80000>` — "We use CPU0's DGT for
  the watchdog". Mainline `drivers/watchdog/qcom-wdt.c` adds that offset to the
  reg base before mapping (verified in the pinned linux-7.3.8 tree, 2026-12-08)
  and selects the APCS layout via the node's `qcom,kpss-timer` compatible
  (`reg_offset_data_apcs_tmr`). The real AP watchdog registers are therefore at
  **`0x0208a000`**: `WDT_RST +0x38`, `WDT_EN +0x40`, `WDT_STS +0x44`,
  `WDT_BARK_TIME +0x4C`, `WDT_BITE_TIME +0x5C`. The counter runs at the
  32768 Hz `sleep` clock rate — the node's 27 MHz `clock-frequency` belongs to
  the GPT/DGT timer, not the WDT. Device-verified entry values on R094:
  BARK `0x18ff38` = 50.0 s, BITE `0x1b7f24` = 55.0 s, EN 0 while idle.
  The raw `0x0200a000` window is a per-CPU alias that must **never** be
  accessed: a read-only probe of it hung the handset until a watchdog reset
  (E32; see the incident capture's resolution note). Mainline never touches it.
- **Why it matters:** this is the watchdog that resets the Krait application
  processor. It is reachable from the non-secure side (our 2026-12-08 reads of
  `0x0208A000` worked), so our kernel can touch it directly. It is the one most
  likely to bite during bring-up.
- **Why the upstream driver can't do it here:** `qcom_wdt`'s probe calls
  `devm_clk_get_enabled()` for the `sleep` clock. This kernel is inherit-state
  and omits `COMMON_CLK_QCOM` on purpose (`rainier-handoff.fragment` /
  `rainier-device.fragment`), so that clock is never registered and the driver
  fails. Confirmed on QEMU: the built-in `qcom_wdt` binds the synthetic node
  and logs *"failed to get input clock"*. We must not add the clock controller
  just to feed a watchdog — that would reprogram the clock tree we are trying
  to inherit.
- **What we do:** `kernel/rainier_wdt.c` (config `RAINIER_WDT_TAKEOVER`, wired by
  `kernel/patches/0001-rainier-ap-watchdog-takeover.patch`; the build script
  applies that patch idempotently). An `early_initcall` finds the
  `qcom,kpss-wdt-msm8960` node in DT, reads its `cpu-offset`, maps the
  offset-adjusted base (mainline semantics), logs raw base + offset + effective
  base and the entry state (`EN`/`STS`/`BARK`/`BITE` at the APCS offsets), and
  by default **disables** the watchdog (`WDT_EN = 0`, then `WDT_RST = 1` to
  clear the counter, `wmb()` after). No clock is touched.
  - `rainier.wdt=pet` instead pets it once and leaves it enabled.
  - `rainier.wdt=ignore` leaves it completely alone.
  - The default (`off`) is right for the first boots: we want no surprise reset
    while reading the serial trace. Once the system is stable, the normal
    `qcom_wdt` driver (with a real clock) can own it again.
- **Timing:** the hook runs at an `early_initcall`, observed at **t ≈ 0.05 s**
  in QEMU — far inside any QNX bark/bite interval (seconds). If a future
  measurement showed a sub-100 ms bite, the hook would move to the machine
  descriptor's `.init_early`/`.map_io`; not needed for QNX.
- **Validation (2026-12-08):**
  - First device-profile build succeeded end to end: `CONFIG_RAINIER_WDT_TAKEOVER=y`,
    patch applied by `scripts/build-rainier-kernel.sh`, deterministic outputs in
    `artifacts/rainier-device/` with SHA256SUMS.
  - DT contract: `tests/test_r094_dts.py::test_ap_watchdog_node_present_for_takeover`
    pins the node, raw base `0x200A000`, the `qcom,kpss-timer` compatible and
    `cpu-offset = 0x80000` in the compiled DTB (9/9 pass).
  - QEMU, no watchdog node (virt DTB): logs *"no AP (kpss) watchdog node in DT;
    nothing to do"* at t ≈ 0.05 s and boots to PID 1
    (`boot/tests/qemu_rainier_appended_dtb.py`, Part C).
  - QEMU, synthetic R094-shaped node (`boot/tests/qemu_rainier_wdt_node.py`):
    logs raw base + `cpu-offset`, effective base `0x0208a000`, APCS-layout
    `EN/STS/BARK/BITE` reads, *"AP watchdog disabled for bring-up"*, and the
    kernel boots past the hook to the probe end marker — proves
    find → read offset → map adjusted base → APCS read/write → log end to end.
    (The early *"Can't get irq"* / -22 line and the `qcom_wdt` clock failure
    are documented harmless noise in that test's docstring.)
  - The live handset proof remains the first hand-off: the `EN`/`STS`/`BARK`/
    `BITE` the hook prints at entry is the first hard evidence of whether QNX
    left the AP watchdog armed. Note the earlier buggy hook would have written
    `EN`/`RST` at `0x0200a004`/`0x0200a008` — inside the window that hung the
    phone — so this fix is a live-safety prerequisite, not cosmetics.

## 2. PMIC (PM8921/PM8922) watchdog — NOT handled here

- **Where:** inside the PMIC (PM8922 on this handset, E23), reached over SSBI
  (the MSM8960 PMIC bus), not a memory-mapped register our kernel can `writel`.
- **Status:** out of scope for the first-boot hook. Servicing or disabling it
  needs an SSBI transaction (`drivers/mfd/pm8xxx`/`ssbi`), which again pulls in
  SoC infrastructure we are deliberately not bringing up yet.
- **Is it armed?** Yes on R094: thermal/PMIC watchdog control `0x2B1` = `0xC6`
  (the same value bb2droid expects on the Classic; E26). It is the INFERRED
  source of the E32 hang→reset. **Mechanism now fully documented (E38):**
  kick = masked write of 2 to bits 1:0, stock daemon kicks every 40 s, unkicked
  bite at 53–54 s (reset reason 0x565). The captured QNX `watchdog` binary
  confirms the stock daemon's structure. Port design (mainline
  `ssbi@500000` + `drivers/mfd/ssbi.c`, `rainier_tft` driver):
  `docs/rainier-watchdog-service.md` §1.

## 3. TrustZone secure watchdog — NOT handled here

- **Where:** owned by the secure monitor (TZ). Not touchable from the
  non-secure side at all; it is serviced via an `SMC` into TZ (this is what
  bb2droid's TZ pet does). On stock BB10 the `bide-msm8x60` daemon pets it
  every 480 s (bb2droid's `tzwdt-state` reader).
- **Status:** out of scope for the hook, but **fully designed (E39)**:
  `docs/rainier-watchdog-service.md` §2 — bide pets every 480 s (reset at
  577–600 s after the last pet, cannot be disabled); pet = SHA-256 token over
  a counter + this boot's secret H, stock command shape into the stock SCM
  buffer + stock smc; loader harvests the state into the park page (offsets
  valid as-is on this handset — E35 bit-identical binaries), kernel `rainier_tz`
  pets from a CPU0-pinned 240 s timer. TZ acceptance on the Q5 is proven only
  by the first live hand-off.
  An external review's reading (EXACT mechanics unconfirmed — open question for
  the bb2droid author): in a RAM-only hand-off the Linux side issues the SMC
  pets itself, fed with state harvested from `bide-msm8x60` before the jump.
- **Risk:** this is the one we cannot pre-empt from Linux. If it is armed, it
  can reset the phone on a fixed interval (~480 s) regardless of what we do to
  the AP watchdog.

## How first boot tells the three apart

The AP-watchdog hook logging its entry state, plus *when* (if) the phone resets,
is the diagnostic:

| First-boot symptom | Most likely cause |
|---|---|
| Hook logs `EN=0x1` and, without the hook, the board had reset early | AP watchdog was armed; disabling it (default) fixes it. |
| Hook logs `EN=0x0` | QNX left the AP watchdog off; the AP watchdog is not the reset source. |
| Boot proceeds, then resets at a **fixed** interval with AP watchdog disabled | PMIC or (more likely) TrustZone watchdog is armed — needs SSBI or an SMC pet, which is future work. |
| No reset, boot just hangs | Not a watchdog — a driver/console/clock issue. |

So the plan is: disable the one watchdog we can (AP), capture the serial trace,
and let the first boot's behaviour tell us whether the PMIC/TZ watchdogs are
armed before we invest in SSBI/SMC servicing for them.
