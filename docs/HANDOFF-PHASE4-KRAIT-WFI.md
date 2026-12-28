# Phase 4 Handoff — Krait `WFI` Immediate-Wakeup Fix & SAW2 Retention (`PM_SLEEP_MODE_RET`)

> **Date:** 2026-12-12  
> **Device:** BlackBerry Q5 (`SQR100-3` / `R094 Rev 14`, `MSM8960`, Krait 200 `MIDR = 0x511f04d4`)  
> **Kernel:** Mainline Linux `7.3.8` (`rainier-sysadmin`), Boot #32  
> **Status:** **WFI fix PERMANENT and VERIFIED on Boot #33** (`0006` v2, 94–99% `state0` residency, no module). `CPU_RET` enters/exits without hanging but makes cross-CPU wakeups very slow → kept OFF by default. Unplugged active idle **1,211 → 912 mW (−299 mW, ≈ +33% runtime)**. See §7.

---

## 1. Non-Negotiable Safety Rules

1. **NEVER** touch internal eMMC (`/dev/emmc/uda0`, `/dev/emmc/user0`, `/dev/emmc/os*`, `/var/rootdata`, `/dev/hd0..hd7`). `&sdcc1` MUST remain `status = "disabled"` in DTS.
2. **NEVER** probe raw `0x0200A000` (AP WDT is `0x0208A000` for CPU0, `0x0209A000` for CPU1).
3. **NEVER** run `npa_dump_qnx_asic_AF` on the handset.
4. **NEVER** run BlackBerry Passport (`MSM8974`) binaries, DTBs, or PMIC code on the Q5 (`MSM8960`).
5. **NEVER** dump `/sys/kernel/debug/regmap/500000.ssbi:pmic/registers`.
6. **NEVER** read Krait L2 indirect register `0x000` via `krait_get_l2_indirect_reg(0x000)` — it faults while holding `krait_l2_lock` and deadlocks the kernel.
7. **ALWAYS** launch Linux with `--tzwdt-state /dev/shmem/rainier-tzwdt.state` after verifying `token=MATCH`, and **NEVER** reboot the Q5 without the user's explicit go-ahead.
8. **BB10 screen wake note:** `/pps/system/navigator/control` `msg::wakeupDevice` does NOT wake the physical panel/LM3585 once BB10 has powered them off. Always ask the user to **tap the Power button on BB10** right before firing `handoff-loader` so the LCD comes up lit in Linux.
9. **BB10 `pathtrust` note:** Run `/proc/boot/pathtrust '!<bin>'` **before** executing a newly copied binary. If you accidentally execute it first, QNX caches the untrusted vnode; fix by copying to a new filename (`cp bin bin2`) and running `pathtrust` on `bin2`.

---

## 2. The Breakthrough — 296 ns Krait `WFI` Immediate-Wakeup Bug Solved

### Symptom (Discovered on Boot #32)
When `CONFIG_ARM_QCOM_SPM_CPUIDLE=y` was enabled in Boot #32, both Krait cores were observed spinning at **~359,000 `WFI/sec`** at 1242 MHz (~170,000 `WFI/sec` at 384 MHz). Even raw `dsb; wfi` and `dsb; wfe; dsb; wfe` with IRQs masked returned in **296–445 ns** on both CPU0 and CPU1.

Ruled out empirically on live silicon:
- Not pending IRQ/FIQ/Async Abort (`CP15 ISR = 0x0`, `GICD EN & PEND = 0x0`, `GICC CTLR=1 PMR=0xf0 HPPIR=0x3ff`).
- Not `SAW2` `SPM_CTL` enable, not `DGT` timer, not `DBGDSCR` halt/monitor debug (`0x0307000e` / `0x03070002`).
- Even `handoff-loader`'s bare-metal CPU1 `WFE` park stub spun `2,548,557` times in ~5 ms — proving the state was inherited from BB10/TZ before Linux booted.

### Root Cause (Verified Live on Boot #32)
BB10 hands off both Krait 200 (`0x511f04d4`) cores with implementation-defined CP15 register **`p15, 7, Rt, c15, c0, 5` = `0x00030000`**:
- **Bit 16 (`0x00010000`)** — Krait `WFE`-as-NOP erratum chicken bit (`CONFIG_MSM_KRAIT_WFE_FIXUP` in CAF `msm-3.4`). **Keep this bit SET** for spinlock `WFE` erratum safety.
- **Bit 17 (`0x00020000`)** — **Krait `WFI`-as-NOP chicken bit!** While set, every `WFI` instruction completes immediately (~297 ns) without halting or clock-gating the core.

### Live Hardware Proof (`wfi_diag4.ko` with 5 ms pinned `hrtimer`)
```text
wfi_diag4: cpu1 orig c15_7_5=0x00030000
wfi_diag4: orig     (0x00030000 -> rb 0x00030000) wfi=      297 ns
wfi_diag4: clr16    (0x00020000 -> rb 0x00020000) wfi=      445 ns
wfi_diag4: clr17    (0x00010000 -> rb 0x00010000) wfi=5,035,703 ns  <-- exact 5 ms hrtimer!
wfi_diag4: clr16_17 (0x00000000 -> rb 0x00000000) wfi=1,811,704 ns  <-- woken by real IRQ!
```

### Live Residency Proof (`krait_wfi_enable.ko`, `state1` disabled, Boot #32)
Clearing only bit 17 (`0x00030000 -> 0x00010000`) on both cores via `on_each_cpu()`:
```text
krait_wfi_enable: cpu0 c15_7_5 0x00030000 -> 0x00010000
krait_wfi_enable: cpu1 c15_7_5 0x00030000 -> 0x00010000

cpu0 state0 (WFI): 43 entries/3s (14.3/s), 2,981,136 us (99.4% residency)
cpu1 state0 (WFI): 55 entries/3s (18.3/s), 2,989,259 us (99.6% residency)
```
Result: **359,000 WFI/s → 14.3–18.3 WFI/s**, **99.4% / 99.6% true clock-gated WFI residency**, zero hangs, display lit (`fb0`), Wi-Fi UP, instant SSH.

---

## 3. Why `CPU_RET` (`state1`, SAW2 Retention) Hung on First Real Entry

In Boot #32, uncommitted patch [`kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch`](../kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch) added:
- `spm_reg_8064_cpu.pmic_data[0] = 0x0088009C` (800 mV retention in `[23:16]`, active voltage in `[7:0]`)
- `spm_reg_8064_cpu.pmic_data[1] = 0x00A4001C` (unchanged from mainline `apq8064` table)
- `seq[16] = { 0x00, 0x05, 0x03, 0x0D, 0x0B, 0x00, 0x0F }` (`MSM_SPM_MODE_POWER_RETENTION` from CAF `board-8960.c`)

When `krait_wfi_enable.ko` was first loaded **with `state1` still enabled**, both cores entered `seq[16]` for the very first time and one core hung (ICMP `ping` still replied in 1 ms on the surviving core, `sshd` stalled).

**Likely root cause:**
- ~~In `seq[16]`, opcode `0x05` sends `PMIC_DATA_1[7:0]` (`0x1c`), which is lower than BB10's own value~~ **WITHDRAWN (Boot #33):** under the FTSMPS band-2 encoding (`0x80 | n`, 700 mV + 12.5 mV·n) `0x1c` ≈ 1050 mV and `0x2a` ≈ 1225 mV, and `PMIC_DATA_1` is rewritten by `smp_set_vdd_v1_1()` on every OPP change anyway (VERIFIED: `0x00940014` at 384 MHz, `0x00aa002a` at 1242 MHz). The retention level is `PMIC_DATA_0[23:16]` = `0x88` = 800 mV. A more likely Boot #32 culprit is the cross-CPU wakeup problem in §7.
- Earlier live register dump of `SAW0` (`0x02089000`) / `SAW1` (`0x02099000`) on Q5 showed:
  - `+0x28 (PMIC_DATA_0) = 0x008800aa`
  - `+0x2c (PMIC_DATA_1) = 0x00aa002a` (`0x2a` ≈ 1225 mV at 1242 MHz; it tracks DVFS)
- Also check whether BB10's original `SAW0/SAW1` sequence bytes (`0x02089080..0x020890a4`) differ from `board-8960.c` (dump them from BB10 or before `spm.c` probes!).

---

## 4. Uncommitted Files Currently in the Repo

`git status -sb` in `rainier-linux` (`main` branch, HEAD `21d3bc6`):
- `M kernel/config/rainier-sysadmin.fragment` (adds `CONFIG_ARM_QCOM_SPM_CPUIDLE=y`)
- `M kernel/qcom-msm8960-blackberry-rainier.dts` (adds `idle-states` / `CPU_RET` `qcom,idle-state-ret`)
- `?? kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch` (adds `spm_enter_wfi_state`, `spm_enter_ret_state`, non-fatal `qcom_scm_set_warm_boot_addr()`, and `seq[16]` `PM_SLEEP_MODE_RET`)

Live kernel module currently loaded on the Q5 (if still booted on Boot #32):
- `/tmp/krait_wfi_enable.ko` (`insmod` clears bit 17; `rmmod` restores bit 17)
- `state1/disable = 1` on both `cpu0` and `cpu1`.

---

## 5. Exact Next Steps for the Next Agent

### Step 1 — Measure Unplugged Power Delta of Real Krait `WFI` (Zero Reboot!)
On Boot #32 (with `state1/disable = 1` on both CPUs!), ask the user to unplug USB and measure over Wi-Fi SSH using the `POWER-AUDIT-PHASE1` multi-sample protocol (`MAX17047` `current_now` × `voltage_now`, 15 s settle + 30 samples, USB-cable guard):
1. **Real `WFI` ON** (`krait_wfi_enable.ko` loaded, `c15_7_5 = 0x00010000`, `99.5%` WFI residency)
2. **Real `WFI` OFF** (`rmmod krait_wfi_enable`, `c15_7_5 = 0x00030000`, `359,000 WFI/s` baseline)
3. Reload `insmod /tmp/krait_wfi_enable.ko` right after.

Record exact `mW ± SEM` delta! (Expected: significant drop from the 1,211 mW Phase 1 baseline.)

### Step 2 — Fold the `c15, c0, 5` Bit 17 Fix Permanently into the Kernel
Add a clean per-CPU clear of bit 17 (`0x00020000`, preserving bit 16 `0x00010000`!) in [`kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch`](../kernel/patches/0006-rainier-qcom-spm-retention-cpuidle.patch) inside `spm_cpuidle_register()` (via `smp_call_function_single(cpu, krait_clear_wfi_disable, NULL, 1)`):
```c
static void krait_clear_wfi_disable(void *info)
{
	u32 val;

	/* Krait 200 (0x511f04d4): BB10 leaves p15,7,c15,c0,5 = 0x00030000.
	 * Bit 16 = WFE-as-NOP erratum workaround (keep set).
	 * Bit 17 = WFI-as-NOP (clear so WFI actually clock-gates the core).
	 */
	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r"(val));
	if (val & BIT(17)) {
		val &= ~BIT(17);
		asm volatile("mcr p15, 7, %0, c15, c0, 5; isb" : : "r"(val));
	}
}
```
> **Note:** Until `CPU_RET` is verified safe in Step 3, either keep `CPU_RET` disabled by default (`status = "disabled"` in DTS or `state1` omitted) so the next kernel boots straight into rock-solid **pure Krait `WFI` (`state0`)**!

### Step 3 — Debug & Safely Test `CPU_RET` (`PM_SLEEP_MODE_RET`, SAW2 Retention)
1. Dump BB10's untouched `SAW0` (`0x02089000..0x020890b0`) and `SAW1` (`0x02099000..0x020990b0`) **while in BB10** (or before `spm.c` overwrites `seq[]`) to see BB10's exact retention `PMIC_DATA_0/1` and `seq[]` bytes.
2. Update `spm_reg_8064_cpu.pmic_data[1]` from `0x00A4001C` to match Q5's safe retention rail (e.g. `0x00AA002A` as observed in BB10, or `0x009C0088` = 800 mV — verify PM8921 FTSMPS VSEL band encoding first!).
3. Test `state1` on **CPU1 ONLY** first (`cpu0/cpuidle/state1/disable = 1`, `cpu1/cpuidle/state1/disable = 0`), verify `cpu1` enters/exits `CPU_RET` cleanly and stays responsive, then enable on CPU0 and measure the additional unplugged `mW` delta!

### Step 4 — Commit & Push to GitHub (`xaksh/rainier-linux`)
- Commit verified patches + docs on local `main`.
- Sync clean files to `rainier-public` branch (no personal paths, LAN IPs, emails, or credentials; commit as `xaksh <xaksh@users.noreply.github.com>`) and push `rainier-public:main`.

---

## 6. Bonus Finding — Exact LCD Panel + LM3585 Bias Power (~252 mW)
During an earlier Boot #32 measurement where BB10 had powered off the LCD panel + LM3585 bias before handoff, unplugged idle draw dropped from **1,211 mW → 959 mW** (**-252 mW**). This confirms the exact upper bound for future Phase 3 (DSI1 video-mode PHY re-init + panel powerdown).

---

## 7. Boot #33 Results (2026-12-12, `0006` v2, kernel `#33`)

Build: `scripts/build-sysadmin-kernel.sh` (config fragment re-synced so the
`.config` is identical to Boot #32's `/proc/config.gz`; only the `0006` v2 code
differs). Handoff: standard BB10 path, user tapped Power before `handoff-loader`.

### Boot log (VERIFIED, verbatim)
```text
qcom_spm 2089000.power-manager: bb10 saw2: cfg 0x0000001f sts0 0x00003000 sts1 0x000000a0 vctl 0x000000a0 avs 0x5000012c spm_ctl 0x00000000 pmic_dly 0x02000204 data0 0x006000a4 data1 0x00000024
qcom_spm 2089000.power-manager: bb10 saw2 seq[0..31]: 24000f03 03091054 30541001 0f30240c 10542400 0b010709 0c305410 0e0f3024
qcom_spm 2099000.power-manager: bb10 saw2: cfg 0x0000001f sts0 0x0000301e sts1 0x000000a0 vctl 0x000000a0 avs 0x5000012c spm_ctl 0x00000000 pmic_dly 0x02000204 data0 0x0060008c data1 0x0000000c
qcom_spm 2099000.power-manager: bb10 saw2 seq[0..31]: 24000f03 03091054 30541001 0f30240c 10542400 0b010709 0c305410 280f3024
qcom-spm-cpuidle qcom-spm-cpuidle: Krait WFI fixup (CAF msm_arch_idle CPMR bit 17) on; retention disabled by default
qcom-spm-cpuidle: cpu1 MIDR 0x511f04d4 CPMR(c15,c0,5) 0x00030000 (bit16 WFE-NOP 1, bit17 WFI-NOP 1)
qcom-spm-cpuidle: cpu0 MIDR 0x511f04d4 CPMR(c15,c0,5) 0x00030000 (bit16 WFE-NOP 1, bit17 WFI-NOP 1)
qcom-spm-cpuidle qcom-spm-cpuidle: l2 saw2 (read-only): cfg 0x00000000 sts0 0x00003000 sts1 0x00000000 vctl 0x00000000 avs 0x00000000 spm_ctl 0x00000000 pmic_dly 0x00000000 data0 0x00000000 data1 0x00000000
qcom-spm-cpuidle qcom-spm-cpuidle: l2 saw2 seq[0..31]: 20000f03 07486434 64502048 0f503404 64341000 10480748 34046450 61120f50
```
Observations:
- BB10 hands off both CPU SAWs with `spm_ctl = 0` (SPM disabled); the L2 SAW
  is also disabled (`spm_ctl = 0`), so its bit 0 is not set.
- BB10's CPU SAW `seq` bytes 0–15 equal mainline `spm_reg_8064_cpu`; bytes
  16+ are BB10's own sequence (`00 24 54 10 09 07 01 0b …`), not the CAF
  retention sequence. BB10 `PMIC_DATA_0[23:16] = 0x60` (INFERRED band 1,
  ≈ 550 mV); active bytes `0xa4`/`0x8c` = 1150/850 mV, and
  `PMIC_DATA_1 = PMIC_DATA_0[7:0] − 0x80` (same as Linux).

### `state0` (WFI) — VERIFIED
- 10 s at 1242 MHz right after boot: cpu0 **97.9%** (46.9/s), cpu1 **98.5%** (47.6/s).
- 10-minute soak (one 10 s sample each minute): **93.7–98.8%** on both CPUs,
  **19–54 entries/s** (Boot #32 without the fix: ~359,000/s). `rainier-tz`
  3/3 pets OK, 0 failed. Display lit (Xorg, backlight 255), USB SSH fine.
- Wi-Fi associates (home AP, −42 dBm) but `dhcpcd` never got an IPv4
  lease on this boot (link-local only). UNKNOWN whether this is new; there is
  no `wlan0` lease file from any earlier boot either.

### SAW reads on Boot #32 (read-only `/dev/mem`, VERIFIED)
| OPP | `PMIC_DATA_0` (+0x28) | `PMIC_DATA_1` (+0x2c) | `+0x14` |
| --- | --- | --- | --- |
| 384 MHz | `0x00880094` | `0x00940014` (950 mV) | `0x94` |
| 1242 MHz | `0x008800aa` | `0x00aa002a` (1225 mV) | `0xaa` |

Same values on SAW0 and SAW1, and again on Boot #33 at 1242 MHz with
retention live (`spm_ctl = 1`, set by Linux's `spm.c`).

### `state1` (`CPU_RET`) — VERIFIED it enters, but NOT usable yet
Guard: `tools/hardware-probe/krait-wfi/ret-guard.sh` (each line also written
to `/dev/kmsg` for ramoops).
- CPU1 only, both CPUs pinned to 384 MHz, ~2.3 min: 2837 entries, 138.8 s in
  retention, **92.0%** residency over 10 s (35.7/s), 0 stalls, CPU1 responsive.
- CPU1 only at 1242 MHz, 2 min: **90.4%** (14.1/s), 0 stalls. 4/4 TZ pets OK.
- Both CPUs, `schedutil`: the guard (on CPU1, testing CPU0) logged 25
  two-second stalls in ~9 min; they kept happening after CPU0's `state1`
  was re-disabled, while CPU1's stayed enabled. No hang, no kernel warnings,
  6/6 TZ pets OK.
- Cost of 20 `taskset -c 0/1 true` forks: **0.21 s** with retention off;
  **0.45–17 s** with retention on either CPU. With a 2 ms timer on the
  retained CPU: 0.73–1.0 s for 10 forks, against 6.6 s / 1.4 s / 4.2 s quiet.
- HYPOTHESIS: a Krait core in SAW2 retention is not woken promptly by IPIs
  (SGIs), only by its own timer. Cross-CPU work (`smp_call_function`,
  wakeups, migration) then waits until that timer fires. That would also
  explain Boot #32's "one core hung" with `state1` enabled.
- Left `state1` disabled on both CPUs (the boot default).


### Unplugged power, Boot #33 (VERIFIED, 2026-12-12 14:18–14:22)
`tools/hardware-probe/krait-wfi/q5-phase4-measure.sh`, same method as Phase 1
(battery gauge `current_now × voltage_now`, USB-cable guard, 30 samples × 2 s).
Logged `power-mode=AC` at unplug (q5-powerd had not switched to BAT yet);
Wi-Fi associated without IPv4, `power_save` most likely off in phase A (I had turned it off while debugging DHCP; it read `on` again after the B-phase link down/up).
Both differences would raise the draw, so the saving is if anything understated.

| Phase | Boot #32 (WFI-as-NOP, Phase 1) | Boot #33 (real WFI) | Delta |
| --- | ---: | ---: | ---: |
| A: active idle, Wi-Fi up | 1,211.3 ± 7.5 mW | **912.0 ± 6.8 mW** (sd 37.3) | **−299 mW (−24.7%)** |
| B: `wlan0` down | 1,032.7 ± 8.0 mW | **719.4 ± 7.5 mW** (sd 40.8) | **−313 mW (−30.3%)** |

Runtime (INFERRED from the ~6.5 Wh implied by the 1,235 mW ≈ 5.3 h figure):
active idle **≈ 5.4 h → ≈ 7.2 h (+33%)**; Wi-Fi off ≈ 9.1 h.

### Next
1. Fix Wi-Fi IPv4 (DHCP) on Boot #33.
2. Before `state1` again: find how CAF 8960 makes IPIs wake a retained core
   (SAW2 wakeup/`cfg` bits, GIC/MPM routing), and test with an IPI-latency probe.

---

## 8. Phase 4b — Boot #34 (2026-12-12): undervolt, SD/Wi-Fi/USB levers, retention clock finding

Changes: DTS `opp-384000000` 950 → **900 mV**, `opp-486000000` 975 → **925 mV**
(CAF 8960 PVS-nominal); root remounted `noatime,commit=60` with
`vm.dirty_writeback_centisecs=3000` (persisted in `/etc/profile.d/rainier-boot.sh`);
`wifi-up` reworked (stable locally-administered MAC, waits for association,
re-kicks DHCP; copy in `rootfs-overlay/usr/local/bin/wifi-up`).

### Undervolt (VERIFIED)
- SAW0/SAW1 `PMIC_DATA_1` = `0x00900010` (900 mV) pinned at 384 MHz and
  `0x00920012` (925 mV) at 486 MHz.
- SHA-256 stress on both CPUs: 384 MHz 150 s (1632 + 1476 rounds), 486 MHz 60 s
  (597 + 617 rounds), **0 mismatches**, no kernel errors.

### microSD write noise (VERIFIED)
- Before (Boot #33, `relatime`, default commit 5 s): 15 writes / 60 s idle,
  SDCC3 (PIO) IRQ 47 at **~52 IRQ/s**. After: **0 writes / 120 s, 0 IRQ/s**.
- Trade-off: up to ~60 s of unsynced writes can be lost on a hard reset.

### USB controller (VERIFIED)
- `echo 12500000.usb > /sys/bus/platform/drivers/msm_hsusb/unbind` and `bind`
  work; the rebind recreates `usb0` DOWN with no address (re-add
  `172.16.42.1/24` and bring it up). `ci_hdrc.0` has no runtime PM.

### Unplugged power (VERIFIED, `tools/hardware-probe/krait-wfi/q5-phase4b-measure.sh`)
Same method as Phase 1 / §7 (30 × 2 s samples per phase, cable guard).
Wi-Fi associated without IPv4, as in the §7 run.

| Phase | mW (mean ± SEM, sd) | vs |
| --- | ---: | --- |
| A: active idle, `schedutil` | **879.8 ± 7.6** (41.8) | Boot #33: 912.0 ± 6.8 → **−32 mW** |
| B: both CPUs pinned 384 MHz / 900 mV | 866.7 ± 3.3 (18.1) | A: −13 mW (`schedutil` already sits at 384 MHz) |
| C: as B + `msm_hsusb` unbound | **824.2 ± 2.3** (12.7) | B: **−42.5 mW** (USB controller/PHY idle cost) |

Total since Boot #32: **1,211 → 880 mW** active idle (< 900 mW target met);
**824 mW** with USB powered down. Runtime (INFERRED, ~6.5 Wh): ≈ 7.4 h,
≈ 7.9 h with USB off.

### Retention (`state1`): real root cause (VERIFIED)
- With `local-timer-stop` (broadcast `bc_hrtimer`) retention was still broken:
  `sleep 10` took 17.8 s and 20 forks took 15–26 s.
- Against the PC clock: with CPU1 in retention, `taskset -c 1 sleep 3` reported
  **5.8 s on the phone but took 19.9 s of real time**. With retention off: 3.01 s
  phone / ~3.4 s PC (including ssh). The phone's clock ended ~13 s behind.
- So SAW2 retention **stops the only clocksource, `dg_timer`** (DGT), not just
  wakeups. IPIs are still serviced in ~8 µs median.
- `local-timer-stop` removed from the DTS again (no effect).
- **Fix needed before `state1`:** a clocksource that keeps running in
  retention (e.g. the 32 kHz sleep-clock GPT), or keep DGT's clock alive in
  retention (CAF 8960 timer/SPM handling).

### Wi-Fi DHCP (OPEN)
Stable MAC is applied and wlan0 associates, but on both Boot #33 and #34 the
boot-time DHCP got no answer (link-local only) until a later rebind or link
bounce (`dhcpcd -n wlan0` by hand worked; a live re-run of `wifi-up` worked).
HYPOTHESIS: an early-association issue (group key / broadcast frames) in the
first minutes after brcmfmac comes up.

### Next
1. USB auto-off (−42 mW) is BLOCKED on the legacy built-in `g_ncm` gadget
   (see §9): migrate to a configfs NCM gadget first, then let `q5-powerd`
   unbind on battery and rebind when the gauge shows charging.
2. Retention: add a retention-safe clocksource, then retest with `ret-guard.sh`
   and the PC-clock check.
3. Wi-Fi boot DHCP.

---

## 9. Follow-up findings (2026-12-12, Boot #34, read-only unless noted)

### USB auto-off is blocked by the legacy `g_ncm` gadget (VERIFIED)
- Gauge with the cable in and `msm_hsusb` unbound: about −1.3 to +2.2 mA
  (95% charge), against about −210 mA on battery. So `q5-powerd`'s
  `current_now > −15 mA` "plugged" test still works while USB is unbound;
  use a few samples, as single readings dip negative.
- The first rebind recreated `usb0`. The second failed:
  `kobject: kobject_add_internal failed for usb0 (error: -2 parent: net)` /
  `udc ci_hdrc.0: failed to start g_ncm: -2`. After that `usb0` is gone until
  reboot (a cable replug does not help). The built-in legacy gadget survives
  only one UDC rebind.
- Needed: a configfs NCM gadget (`CONFIG_USB_CONFIGFS_NCM`, bound by writing
  `UDC`) created by `rainier-init`, keeping the initramfs SSH rescue path.
  Rebinding is then repeatable.

### Clock tree (debugfs `clk_summary`, VERIFIED)
- **L2 runs at 1,350 MHz all the time** (`hfpll_l2` → `krait_l2_pri_mux`;
  `krait-cc` only re-applies BB10's rate at probe and nothing scales it).
- `hfpll0`/`hfpll1` stay enabled at 1,242 MHz while the CPUs run at 384 MHz
  from PLL8 through the secondary mux.
- `usb_hs1_xcvr_clk` (60 MHz) runs with no cable in (part of the 42 mW).
- `sdc4_clk` (Wi-Fi SDIO) runs at 48 MHz all the time. The Wi-Fi SDIO host
  takes ~10 IRQ/s at idle.

---

## 10. Boot #35 (2026-12-12): L2 scaling, configfs gadget, Wi-Fi SDIO fix

### Changes
- Patch 0007 (`CONFIG_RAINIER_L2_SCALE`): a cpufreq transition notifier sets
  the Krait L2 clock from the fastest core (L2 384 MHz up to a 486 MHz CPU,
  810 MHz up to 972 MHz, 1350 MHz above). The voltage is not changed.
  `/sys/module/rainier_l2_scale/parameters/{l2_khz,pin_max,changes}`;
  writing `pin_max` applies at once.
- Legacy `g_ncm` replaced by a configfs NCM gadget made in `initramfs-ssh/init`
  (now versioned in the repo; the build script copies it into the local
  initramfs).
- SDCC4 (Wi-Fi) `max-frequency` 48 MHz -> 24 MHz.

### Results (VERIFIED)
- L2 stress (Boot #34, live module): 80 runs hashing 48 MiB on both cores
  while cpufreq hopped, 226 L2 rate changes, 0 mismatches.
- **Unplugged, USB controller off, 384 MHz cap:** L2 scaling 850.6 ± 62.6 and
  843.1 ± 25.5 mW, L2 pinned at 1350 MHz 852.7 ± 43.7 mW. **The L2 rate makes no
  measurable difference at idle** (INFERRED: L2 is clock-gated while both
  cores sit in WFI). The patch stays (harmless, may help under light load);
  it is no longer a priority lever.
- Total ~847 mW unplugged active idle (Boot #34: 880 mW with USB on).
- (Corrected 2026-12-27: 0x200 is a start bit error, not an overrun, and the halt is
  fixed since kernel #31; see [WIFI.md](WIFI.md).)
- **Wi-Fi SDIO halt root cause:** first error `MCI DATA ERR status=0x200`
  (RX FIFO overrun), then `brcmf_sdio_dpc: failed backplane access over SDIO,
  halting operation`. SDCC4 runs PIO at 48 MHz (24 MB/s into a 64-byte
  FIFO). Since the WFI fix the cores really sleep, and the IRQ latency can
  exceed the ~1–3 µs window (INFERRED). It happened with L2 pinned too. At 24 MHz:
  320 MB bulk scp both ways, 0 SDIO errors (48 MHz failed within 32 MB).
  Recovery without reboot: unbind/bind `121c0000.mmc` on `mmci-pl18x`
  (takes ~2 min while brcmfmac times out), then `wifi-up`.
- Wi-Fi got IPv4 at boot without a rebind on Boot #35.

### USB auto-off: still blocked (VERIFIED)
- q5-powerd switched the controller off on battery and back on when the
  charger appeared. After the rebind the UDC cannot start **any** gadget:
  `udc ci_hdrc.0: failed to start rainier: -2`. A freshly made NCM function
  gives `kobject_add_internal failed for usb0 (error: -2 parent: net)`, the
  same as legacy `g_ncm` on Boot #34. The unbind logs `resource: Trying to
  free nonexistent resource <0x12500200-0x125003ff>`. So the fault is in the
  `ci_hdrc_msm` unbind/rebind path, not the gadget type. Auto-off is now
  opt-in (`/etc/rainier/usb-autooff`) and off by default.
- Next: keep the driver bound and test detaching the gadget (`UDC=""`) plus
  PHY low-power mode, or fix the `ci_hdrc_msm` remove path.
- Host side: the configfs gadget shows up as a new Windows device whose
  adapter has no IPv4. `ssh root@fe80::<usb0 link-local>%<ifindex>` works
  with no host changes. `init` now sets `bDeviceClass=0x02` and mounts
  configfs inside the rootfs (a plain `/sys` bind does not carry it).

---

## 11. Boot #36 (2026-12-12): Wi-Fi SDIO halt is NOT fixed by the clock

- Handoff fine. configfs is now visible in the rootfs, the gadget is
  configured, and the PC reaches the phone over USB via IPv6 link-local.
- Bulk scp stress (32 MiB each way, repeated) still halts brcmfmac:
  - **24 MHz (fresh boot): failed after ~100 MB** (MCI status 0x8 / 0x200,
    `failed backplane access over SDIO, halting operation`).
  - 24 MHz with cpuidle state0 "disabled" via sysfs: failed in the first
    transfer (state0 usage kept rising, so WFI was not really off; the test
    is inconclusive about WFI).
  - 16 MHz (debugfs `clock` 12 MHz -> actual 16 MHz): 3 of 6 rounds failed,
    17 SDIO errors.
- So the Boot #35 "24 MHz fixes it" (one passing 320 MB run) was luck.
  **Correction: the SDIO halt under sustained traffic is OPEN and does not
  depend on the clock.** `max-frequency = <24000000>` stays (harmless).
  The DTS comment overstates it.
- Next candidates: brcmfmac `sdio_wq_highpri=1`, disable SDIO glomming
  (`brcmfmac.txglom`/rx glom), check whether it reproduces with the Boot #32
  kernel (no WFI fix) to settle whether it is a WFI regression, and SDCC4
  DMA (DML/BAM) instead of PIO. Recovery without reboot: `/root/sdio-reset.sh`
  (mmci unbind/bind + `wifi-up`, about 3 min).

### Boot #36 discriminator runs (32 MiB scp each way per round, stop at first failure)

| Setup | Result |
|---|---|
| 24 MHz, power_save off | failed in round 2 (64 MB) |
| performance 1242 MHz, L2 pinned 1350 MHz | failed in round 4 (192 MB) |
| + both cores spinning (cpuidle state0 usage delta 0, no WFI at all) | failed in round 5 (256 MB) |
| + mmci IRQ 48 moved to CPU1 (perf, L2 max) | **8/8 rounds, 512 MB, 0 SDIO errors** |
| mmci IRQ on CPU1, back to schedutil + L2 scaling + power_save on | failed in round 2 (64 MB) |

- **Not WFI wake latency:** it fails with both cores busy and never idle.
  Not CPU/L2 frequency or Wi-Fi power save alone either. The halt is
  intermittent (roughly one per 64–300 MB). The single clean 512 MB run is
  suggestive, not proof.
- brcmfmac is built in. `sdio_wq_highpri` does not exist in 7.3.8, and
  `txglomsz` is boot-only (perm 0), so glom tests need a cmdline change
  (`scripts/pack-q5-bundle.sh` `CMDLINE`) and a reboot.
- The OOB host-wake IRQ (GPIO 42, `brcmf_oob_intr`, edge) cannot be moved
  off CPU0 (msmgpio refuses affinity).
- Next: `brcmfmac.txglomsz=0` (or 1) on the cmdline; an A/B on the Boot #32
  bundle; a longer run with the mmci IRQ on CPU1 at the default settings; SDCC4 DMA.

### Wi-Fi halt A/B across kernels (VERIFIED, 2026-12-12)
- **Boot #32 backup bundle** (before the WFI fix: WFI-as-NOP, SDIO 48 MHz,
  legacy g_ncm): the same bulk test halted after 320 MB with the identical
  signature (`MCI DATA ERR status=0x200`, `RXHEADER FAILED: -70`,
  `failed backplane access`). **The halt is a long-standing bug in the BCM4334
  SDIO path, not a regression from the power work.**
- **Boot #37** (Boot #36 kernel plus `brcmfmac.txglomsz=0` on the cmdline):
  halted in the first round (<32 MB). TX glomming is not the cause; the
  cmdline change was reverted.
- The first error is always an RX-side overrun (0x200) during
  `brcmf_sdio_readframes`. Remaining options: SDCC4 DMA (DML/BAM) instead of
  PIO; mmci PIO tuning (FIFO half-full IRQ threshold); a brcmfmac
  watchdog/recovery that resets the bus automatically instead of halting.

### Workaround: `wifi-watchdog` (VERIFIED, Boot #37)
`/usr/local/bin/wifi-watchdog` (started from `rainier-boot.sh`) follows the
kernel log and runs `/usr/local/bin/sdio-reset` on `failed backplane access
over SDIO, halting operation`, at most once per 5 min (log: `/run/wifi-watchdog.log`).
In a provoked halt, Wi-Fi was back on its own 111 s later.

### SDCC4 DMA plan (not started; no reboot yet)
- mainline `qcom-msm8960.dtsi` has BAM only for SDCC1 (`0x12402000`) and
  SDCC3 (`0x12182000`). apq8064 has an SDCC4 BAM at `0x121c2000`, but on 8960
  SDCC2/4/5 used the **ADM (data mover)** with CRCI flow control in CAF
  (INFERRED: from the dtsi and the CAF layout). A read-only `/dev/mem` read of
  BAM_CTRL/REVISION gave 0 at both `0x121c2000` and `0x12182000`, so it is
  inconclusive.
- Path: enable `CONFIG_QCOM_ADM` (mainline `qcom_adm.c`, used on ipq8064);
  add an 8960 ADM node (base, EE, IRQ, ADM0 clocks/resets: UNKNOWN until
  checked against CAF msm-3.4 `devices-8960.c` / `mach/dma.h`); give `&sdcc4`
  `dmas` with the SDC4 channel and CRCI. mmci's dmaengine path works with
  ADM as long as the variant does not use the DML (SDCC4 has none), but it
  must pass the CRCI through `qcom_adm_peripheral_config` in
  `dmaengine_slave_config`, which needs a small mmci patch.
- Risk: the ADM is shared with the modem and TrustZone (EE/channel
  ownership). A wrong channel/EE could disturb the modem or fault. mmci falls
  back to PIO if channel setup fails.

### Boot #38: SDCC4 BAM DMA fails (VERIFIED, reverted)
- CAF msm-3.4 `devices-8960.c`/`irqs-8960.h` (Samsung d2 and HTC trees
  agree): SDC4 BAM at `0x121C2000` (2 × 4 KiB), `SDC4_BAM_IRQ` = SPI 95, DML at +0x800,
  and no ADM path for any SDCC on 8960. This supersedes the ADM plan above.
- With `sdcc4bam` + `dmas`, mmci picked up the channels (`DMA channels RX
  dma2chan1, TX dma2chan2`), but the firmware download hung:
  `brcmf_sdiod_ramrw` -> `mmc_wait_for_req_done` blocked for more than 122 s, so there was no
  `wlan0`. The BAM IRQs (GIC 127/128/130) stayed at 0. BAM_CTRL, REVISION and
  NUM_PIPES still read 0 after `bam_dma` init, so writes do not take: the
  BAM is not reachable from the apps EE (INFERRED: xPU-protected by TZ or
  held off by BB10; the SDCC3 BAM reads the same). Reverted; SDCC4 stays PIO.
- The Wi-Fi halt workaround remains `wifi-watchdog`. Remaining software
  levers: mmci PIO path (FIFO threshold / IRQ handling), brcmfmac RX
  tuning.

## 12. Boot #39 batch (built, not yet booted)
All new items are off by default and switched at runtime; one boot tests all.

1. **Pocket Wi-Fi off** (`q5-pwrkeyd` + `wifi-off`, userspace): Wi-Fi goes down
   after 5 min of pocket sleep and comes back on wake. Delay in
   `/etc/rainier/pocket-wifi-off-s` (0 = never). Expected −179 mW (Phase 1, VERIFIED delta).
2. **Scanout stop on fb blank** (`rainier_fb.c`, `board_q20_display.pocket_stop`):
   `1` = MDP DSI video timing generator off (MDP + 0xE0000); `2` = also DSI
   PLL/PHY/host down, all DSI1 registers saved and replayed on unblank in CAF
   `mipi_dsi_phy_init()` / `mipi_dsi_on()` order (CAF msm-3.4 `mdp4_overlay_dsi_video.c`,
   `mipi_dsi.c`, `msm_dss_io_8960.c`). `blank_max_ms` = self-unblank safety net.
   q5-pwrkeyd already writes `fb0/blank`, so pocket sleep uses it once enabled.
   Note: `DLN0_PHY_ERR` reads `0x88888` on a healthy live picture (Boot #38
   read-only snapshot), so it is a sticky flag, not proof of a lost link.
3. **Retention clocksource** (patch 0008, `rainier_sclk.c`): the RPM MPM sleep-clock
   counter (`0x00200024`, 32765 Hz; CAF `timer.c`, `msm_iomap-8960.h`,
   `MSM_DIRECT_SCLK_ACCESS` selected for 8960) registered as `mpm_sclk`
   (rating 100) only after `echo 1 > /sys/module/rainier_sclk/parameters/enable`.
   Retention test: select it as `current_clocksource`, then enable cpuidle
   `state1` on CPU1 and check drift against the PC and fork latency (`ret-guard.sh`).

Test order on Boot #39: (a) Wi-Fi back + watchdog; (b) `pocket_stop=1` with
`blank_max_ms=10000`, then `2`; (c) `mpm_sclk` read + register + retention;
(d) unplugged measurement of each item that works.

### Boot #39 results (VERIFIED, 2026-12-12)
- **Display stop does not work yet.** `pocket_stop=1` (MDP timing generator
  off 3 s, then on): the kernel reports a clean restart (DSI registers equal
  the healthy Boot #38 snapshot, video engine busy, 0 underruns, 0 DSI
  errors), but the panel froze on its last picture. `pocket_stop=2` (full
  DSI power-down + register replay, PLL locked) left it black. The panel
  needs its own wake commands (DCS Sleep Out / Display On, or a reset +
  init); the existing command steps can't send in video mode (`rddpm`
  -ENODEV). Both stay test-only, default 0.
- **Unplugged deltas** (`q5-phase6-measure.sh`, 30 × 2 s, panel already
  frozen/black so A is not the normal baseline):
  A running 657 ± 11 mW; B1 TG off 625 ± 13; B2 DSI off 609 ± 15;
  C + Wi-Fi off 582 ± 8; A2 restored (incl. wifi-up reconnect) 815 ± 3.
  SoC-side scanout (MDP + DSI) is worth only ~30–50 mW, near the noise. The
  large panel-side share (the Phase 1 ~252 mW panel+bias) needs the panel
  itself asleep, which needs DCS in video mode. Wi-Fi off saved ~27 mW here
  (Phase 1: 179 mW with an older Wi-Fi setup).
- **`mpm_sclk` works:** 99 ticks in 3 ms; with CPU1 retention on, phone
  clock drifted 2 ms over 90 s against the PC and `taskset -c 1 sleep 3`
  took 3.1 s (Boot #34: 19.9 s). Timekeeping is fixed.
- **Retention still unusable:** forks across cores take up to 2.4–3.3 s with
  CPU1 retention on (0.01 s off). So slow cross-CPU wakeup is a separate
  problem from the clocksource. CAF lead: `msm_pm_retention()` uses
  `scm_call_atomic1(SCM_SVC_BOOT, SCM_CMD_TERMINATE_PC, SCM_L2_RETENTION)`
  instead of plain WFI when more than one CPU is online. Left off (state1
  disabled, clocksource back on dg_timer).

## 13. Boot #40 results (panel sleep DCS, USB gadget detach)

Kernel: rainier_fb `panel_sleep` (4387ef9), q5-powerd usb-detach (817b1e0).
Measured with `q5-phase7-measure.sh`, unplugged, 30 x 2 s per phase, gauge V x I.

| Phase | mW |
| --- | --- |
| A0 USB gadget attached, panel on | 674 ± 4 |
| A1 USB gadget detached (UDC="") | 674 ± 7 |
| B  A1 + panel Display Off + Sleep In | 629 ± 6 |
| A2 panel Sleep Out + Display On | 673 ± 4 |

- VERIFIED: DCS short writes through the command DMA work while the video
  engine runs (4/4 DMA done, no DSI errors). The panel goes dark and comes
  back with Sleep Out + Display On; screen confirmed by eye.
- VERIFIED: panel sleep saves ~45 mW, far less than the 190-250 mW estimate
  (the backlight is already off when pocketed; the panel itself is cheap).
- VERIFIED: panel sleep + timing generator stop (pocket_stop=1) leaves the
  panel dark after wake, same as Boot #39. Do not combine; pocket_stop stays 0.
- VERIFIED: USB gadget detach saves nothing measurable (controller and PHY
  clock stay on). Re-attach on replug works (q5-powerd logs "attached").
  Left opt-in (`/etc/rainier/usb-detach`), flag removed on the device.
- Enabled by default from rainier-boot.sh: `panel_sleep=1` (pocket only).
