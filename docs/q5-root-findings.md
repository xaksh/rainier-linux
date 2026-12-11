# R094 values from the live root shell (2026-12-08)

Read-only measurements from the operator's own Q5 (SQR100-3, R094 Rev 14, QNX 8.0.0) over a root shell he set up (`ssh bbq5`). The handset runs BB10 **10.3.3.3216**: the rooting procedure upgraded the OS from the pre-root 10.3.2.2639 (E01/E21) — verified live 2026-12-08 13:35 UTC (E36). All device-session captures in this document are therefore 3216-era. Everything was a read: nothing was written to the phone, no registers were poked, and the phone's boot time was unchanged before and after. Raw captures are on the PC at `rainier-linux/captures/q5-root-2026-12-08/` (keep out of git — proprietary phone files).

## Confirmed hardware facts

- **CPU:** 2× QCT Krait (MP), **1512 MHz** each (core clock, from `pidin info`).
- **RAM:** **2048 MiB** total (`FreeMem 1237–1240MB/2048MB`).
- **SoC/board:** `MSM8960_V3.2.1.1_F_R094_Rev:14`, matching the DTS target.

## RAM map — RESOLVED (value 2)

Full physical map from `pidin syspage=asinfo`. RAM is one contiguous 2 GiB span `0x80000000–0xFFFFFFFF` with carve-outs:

| Region | Range | Size | For Linux? |
| --- | --- | --- | --- |
| smem (modem shared) | 0x80000000–0x801FFFFF | 2 MiB | reserved |
| brl_readram / bootrom + metrics pages | 0x80200000–0x8023FFFF and pages at 0x8024x–0x8025x, 0x80282000 | — | reserved |
| QNX startup + imagefs + bootram | **0x8029EAC4**–0x81CC4227 | ~25.6 MiB | reserved |
| q6_fw (modem firmware) | 0x8D400000–0x8D9FFFFF | 6 MiB | reserved |
| lpass (audio DSP) | 0x8DA00000–0x8EBFFFFF | 18 MiB | reserved |
| tz (TrustZone) | 0x8F700000–0x8F7FFFFF | 1 MiB | reserved |
| efs (modem FS buffer) | 0x8FB00000–0x8FDFFFFF | 3 MiB | reserved |
| reset_info | 0xBF1F6000–0xBF1F6FFF | 4 KiB | reserved |
| **preservedmem** (survives reset) | **0xBF1F7000–0xBFFF6FFF** | **14 MiB** | reserved (hand-off trace/park live here) |
| inactive_ringbuffer / ringbuffer | 0xBFFF7000–0xBFFFEFFF | 32 KiB | reserved |
| ramdump | 0xBFFFF000–0xBFFFFFFF | 4 KiB | reserved |
| modem hole | 0x88400000–0x8D3FFFFF (per hwinfo) and gap 0x86431000–0x883FFFFF | ~80 MiB | reserved |
| **usable sysram (bank 1)** | 0x8FE00000–0xBF1F5FFF | ~755 MiB | **yes** |
| **usable sysram (bank 2)** | 0xC0000000–0xFFFFFFFF | 1024 MiB | **yes** |
| shared IMEM (resetcause) | 0x2A03F008 | — | reserved (below RAM) |

**This matches the bb2droid Q20 map almost exactly** — same smem, same startup base `0x8029EAC4`, same q6_fw/lpass/tz/efs addresses, same 14 MiB preserved-memory block at `0xBF1F7000`, same ramdump at `0xBFFFF000`. The "mostly identical" hypothesis is confirmed at the memory level.

### Device-tree memory node (evidence-backed)

Give Linux the two banks bb2droid proved safe on the Q20, both confirmed as real sysram on this Q5 (clear of every carve-out):

```dts
memory@90000000 {
	device_type = "memory";
	reg = <0x90000000 0x2f100000>,  /* 753 MiB, ends 0xbf0fffff (below reset_info/preservedmem) */
	      <0xc0000000 0x40000000>;  /* 1024 MiB */
};
```

For the hand-off trace/park page, the preserved-memory block is at `0xBF1F7000` (14 MiB) — the same address bb2droid uses on the Classic.

## GSBI9 console clock — VERIFIED (value 1)

- The stock console runs `devc-sermsm8x60 ... -F 0x1a140000` — GSBI9 base, matching the DTS.
- `stty < /dev/ser1` → **115200 8N1**.
- **Offline decode (2026-12-08):** the input-clock value **7,372,800 Hz** (`0x00708000`, and 7372800 / 64 = 115200) appears as a literal 32-bit constant **12 times** in the stock UART device-config binary `devcfg_uart_asic_AF.so` — one per GSBI UART port, GSBI9 among them — and once in `dalconfig-r094.so`. That binary's code path calls `set_input_freq()` with this value.

So the GSBI9 UARTDM input (`GSBI9_UART_CLK`) rate is **7.3728 MHz at 115200 8N1**, now VERIFIED from the stock device-config binary rather than only inferred. Recorded in the R094 DTS.

## PMIC rails — wiring and key voltages RESOLVED (value 3)

PMIC is **PM8922** — corrected 2026-12-08 from the model register (SSBI `0x0E8` = `0x0A`, the value bb2droid's reviewed decoder ties to PM8922 and device-verified on the Classic; hwinfo `pmic_id` `0x0af0` carries the same `0x0A` model byte). The earlier "PM8921" label was an inference from the family DLL name (`ldo-pm892x.so`); PM8921 and PM8922 share the register map. `ldo-r094.conf` also shows which rails BB10 brings up ACTIVE at boot: sensor, temp_sensor, HFPLL, mem, hkadc, touchscreen, disp_prim, disp_prim_dsi, paratek_ctrl. Rail assignments from `ldo-r094.conf` / `libpmic_npa-r094.so`:

| Function | Rail(s) |
| --- | --- |
| eMMC | L5 |
| microSD | L6, L7 |
| display | L10, L17; DSI L2 |
| touchscreen | L8, LVS2 |
| sensors | L11, LVS5 |
| SIM | L15 |
| hkadc | L14 |
| HFPLL | L23, S8 |
| mem / codec | L25 |
| clock digital rail | S3 |
| USB | L3, L4, LVS8 |
| cameras | L16, L2 |
| NFC / flash | LVS4 |

The `mem / codec` row is the PAM logical clients `pm_pam_mem_a_ldo25` and
`pm_pam_codec_a_ldo25` — a 1.25 V codec/external-memory rail that the Classic
also has. It is **not** the SoC VDD_MEM: that rail is **L24** (`0x0DC`), voted
through the RPM (no `clk_regime_mem` PAM entry exists in any captured map), per
bb2droid's reviewed `q20_rails.h`; measured live at 1.05 V on the Q5. Both
boards carry the same split (see the 2026-12-08 correction under [Live PMIC and
rail readout](#live-pmic-and-rail-readout-2026-12-08-second-session)).

**Update 2026-12-08 (second session):** the register/NPA read option was taken
with the operator's approval, using only stock on-phone tools (`analyzer_reg_reader`,
`npa_dump_qnx_asic_AF`, `/dev/pdbg` resources — nothing pushed, no writes beyond
the dump tool's own /tmp files). See [Live PMIC and rail readout](#live-pmic-and-rail-readout-2026-12-08-second-session)
below. The internal `npa_power_modes.xlsx` remains absent; full per-LDO voltage
decode still needs the PM8921/8922 test-bank registers, which take a bank-select
WRITE to read and are out of read-only scope.

## Live PMIC and rail readout (2026-12-08, second session)

Read-only over `ssh bbq5` with the operator's approval, using only stock
on-phone tools: `analyzer_reg_reader` (SSBI byte reads `rs`, 32-bit physical
reads `R`), `npa_dump_qnx_asic_AF`, and `/dev/pdbg` resource reads. Nothing
was pushed and nothing on the phone was written except the dump tool's own
transient /tmp files. No boot-time change; no reset. Raw output and the exact
addresses/decoders used: `captures/q5-root-2026-12-08/pmic-register-readout-2026-12-08.txt`
(gitignored). Register addresses and voltage decoders come from reviewed
in-repo sources only (bb2droid `physmem-read.c`, patches 0048/0052 `q20_rails.h`);
the LDO sweep uses one inferred formula (control = `0x0AC + 2n`, fitted to the
four reviewed addresses) and is labelled INFERRED throughout.

### Resolved (VERIFIED)

- **PMIC part: PM8922.** Model register SSBI `0x0E8` = `0x0A` (bb2droid decode,
  device-verified on the Classic); revision `0x002` = `0xF3`; hwinfo `pmic_id`
  `0x0af0` carries the same model byte. The register map below is the
  PM8921/PM8922 family map bb2droid validated.
- **VDD_DIG (S3) = 1.05 V**, three independent sources agreeing: PMIC control
  register `0x1E0` = `0x98` (advanced-mode decode 750 mV + 24×12.5 mV), RPM
  request word (id 121) = 1,050,000 µV, RPM acknowledge word identical.
- **HFPLL supply A (S8) = 2.05 V**: PMIC `0x1F8` = `0xCB` (legacy decode
  1500 mV + 11×50 mV) = RPM ack word (id 131) = 2,050,000 µV. Matches the
  value documented for the Classic's HFPLL supply A.
- **HFPLL supply B (L23) = 1.8 V**: PMIC `0x0DA` = `0xC6` (normal-range decode).
- **HFPLLs running and locked at entry**: GCC HFPLL0/HFPLL1 MODE = `0x07`
  (output on, not bypassed, not in reset), STATUS = 1, L = `0x16` → 22 × 27 MHz
  = 594 MHz, i.e. DVFS level pl1 of `msm8960.pm` — the cores were downclocked
  while idle over SSH; 1512 MHz (pidin) is the nominal/max figure. This closes
  the "PLL8/HFPLLs up at entry" unknown from the bb2droid gap check for the
  HFPLLs specifically.
- **Thermal/PMIC watchdog control `0x2B1` = `0xC6`** — exactly the value bb2droid
  expects on the Classic (enable=1, mode=1, delay=1, pet=2). Companion reads:
  `0x019` = `0x20`, `0x01A` = `0x1E` (enable bit b7 = 0), `0x01C` = `0xF8`,
  `0x218` = `0xA0`.
- **AP watchdog block (0x0208A000)**: BARK = `0x18FF38` (50.0 s) and BITE =
  `0x1B7F24` (55.0 s) at 32768 Hz — the exact stock values bb2droid recorded on
  the Classic — but **EN = 0 this boot** (the Classic's stock daemon left it 1).
  The kernel's early_initcall takeover (`kernel/rainier_wdt.c`) is therefore
  working with an already-inactive counter; recorded as-is, mechanism not guessed.
- **microSD rail L6 (`0x0B8`) = `0x7D`** — equals the Classic's documented idle
  value; L7 (`0x0BA`) = `0x46` (Classic idle was `0x66`). Card idle at read time,
  consistent with "rails on only while BB10 reads the card". PLDO decode: both
  readings are disable-state at their programmed values (L6 programmed 2.95 V,
  L7 programmed 1.80 V); the L7 difference from the Classic idle is bit 5 only
  (0x46 vs 0x66), which the reviewed voltage decoder ignores (function UNKNOWN).
  The Classic's active values (L6 `0xDD` = 2.95 V, L7 `0xC6` = 1.80 V) are still
  to be captured with a card live.
- **eMMC rail L5 (inferred `0x0B6`) = `0xDD`** (on — the phone runs from eMMC);
  USB rails L3/L4 on (the SSH session runs over USB NCM); camera L16 and SIM L15 off.
  Enable bits of the INFERRED-address sweep agree with the `ldo-r094.conf`
  ACTIVE set except disp_prim L10/L17 (see anomaly below).
- **RPM status page does not report regulators** (all ten regulator words = 0),
  same as the Classic — the request/acknowledge pages are the usable source.
  RPM firmware version `1.1.35909` (different from the Classic's RPM 3.0 build).
- **IMEM resetcause word (`0x2A03F008`) = 0**; download-mode cookies not present.
- **GIC**: distributor enabled (`0x02000000` = 1), TYPER = 2 CPUs / 288 lines.
- **TZ state**: warmboot jump address `0x810a5414` (inside the QNX RAM region);
  CPU1 has entered warmboot 808 times with 809 power-collapse entries and only
  2 exits; reset reason/count 0 on both CPUs. VMID table read (RPM/TZ/AP/...).
- **NPA live states** (`qcore` dump): the `/pmic/client/*` ModeID states match
  the ACTIVE set plus nfc (the conf's last `set_powerman` line is `nfc_ldo`).
- **VDD_MEM is L24 on both boards — bb2droid's map carries over unchanged
  (2026-12-08 correction).** The earlier flag "R094's mem rail is L25, not L24"
  conflated two different rails and is withdrawn. L24 (`0x0DC`) = `0x98` →
  1.05 V is the SoC VDD_MEM (NLDO1200; bb2droid `q20_rails.h`: "L24 0x0DC
  (VDD_MEM, NLDO1200)"), RPM-voted — no `clk_regime_mem` PAM entry exists in
  any captured map. L25 (`0x0DE`) = `0xA8` → 1.25 V is the separate PAM
  logical rail `pm_pam_mem_a_ldo25` (+ `pm_pam_codec_a_ldo25`), a codec/
  external-memory supply the Classic also has. Verification scope: string-level
  VERIFIED in the captured PAM DLLs — `pm_pam_mem_a_ldo25` present in
  `libpmic_npa-r094.so`, `-r094_rev10.so` and `-classicrow.so` (scp'd from the
  device, read-only); no `clk_regime_mem` in any of the three; decode
  arithmetic agrees with the reviewed bb2droid decoders for every measured
  value. The byte-level PAM table contents were not parsed here (the
  "byte-identical SD entries" claim stays with its original source).

### Open / flagged (not guessed)

- **Krait rails (S5/S6) disagree between sources**: PMIC FTSMPS registers
  `0x025`/`0x036` = `0x90` (900 mV decode) while SAW2 CPU0/CPU1 VCTL and STS1
  both hold `0x8C` (850 mV decode, set = actual). bb2droid's rule — S5 must
  equal SAW2 VCTL for the map to be confirmed — **fails on R094**, so the Krait
  rail voltage is 0.85–0.90 V depending on source and the FTSMPS register map
  is UNCONFIRMED on this board. Recorded raw; the hand-off kernel reads none of
  these rails either way (bb2droid approach: inherit, never write). An external
  source suggested DVFS drift between the two reads as an alternative to a map
  mismatch (HYPOTHESIS, unproven; SAW2's internal STS1==VCTL consistency does
  not obviously support it). Either way the question is non-blocking.
- **disp_prim anomaly**: L10 (`0x7B`) / L17 (`0x66`) read enable bit 0 although
  `ldo-r094.conf` marks disp_prim ACTIVE and the panel is lit. Either the
  inferred address or the enable-bit assumption is incomplete for this rail;
  full LDO decode needs the test-bank registers (a bank-select WRITE — out of
  read-only scope).
- **L23/L24 RPM request words** (`0x401`, `0x164190`) do not decode as voltages;
  recorded raw. (The L24 register-vs-PAM question itself is resolved — see the
  VDD_MEM correction above; what remains open is only the RPM word format.)
- **GCC `BB_PLL8_STATUS` (`0x00900158`) = 0** — raw value; decode not established
  from reviewed sources, so no claim about PLL8 is made.
- **AUX clock selects** (krait0/krait1/l2) all read `0x03` — raw; bb2droid's
  AUX decode table was not available in-repo.
- **LVS rails** (LVS1/2/4/5/6/8: paratek, tscreen, nfc/flash, sensor, temp_sensor,
  usb) have no reviewed register addresses; not read. String-level check of the
  captured PAM DLLs confirms `pm_pam_usb_hs1_a_vs8`/`pm_pam_usb_fs1_a_vs8` exist
  in both r094 maps but not in the Classic's `classicrow` — a genuine Q5-side
  addition (rail addresses remain unreviewed).

## Status

| Value | State |
| --- | --- |
| RAM bank layout + preserved memory | RESOLVED (live) |
| Total RAM, CPU count/clock | RESOLVED (2048 MiB, 2× Krait 1512 MHz nominal; HFPLL registers read 594 MHz while idle) |
| GSBI9 console clock | RESOLVED / VERIFIED (7.3728 MHz, 115200 8N1 — literal constant in the stock UART devcfg binary) |
| PMIC part | RESOLVED / VERIFIED (PM8922: model register `0x0E8` = `0x0A`) |
| PMIC rail wiring + boot-active set | RESOLVED (which rails, and which are ACTIVE at boot) |
| Key rail voltages | RESOLVED / VERIFIED (VDD_DIG 1.05 V, HFPLL A 2.05 V, HFPLL B 1.8 V — PMIC register and RPM request/ack agree; microSD idle rail value matches Classic) |
| Krait core rails | FLAGGED (SAW2 0.85 V vs PMIC register 0.90 V; FTSMPS map unconfirmed on R094) |
| Full per-LDO voltages | OUTSTANDING (needs test-bank registers — a bank-select write, out of read-only scope — or the internal power-modes table) |
| Watchdog state | READ OUT + RESOLVED (AP WDT block is `0x0208A000`, APCS layout via mainline `cpu-offset` — E34; EN=0 with stock bark/bite; `0x2B1`=0xC6 as Classic, SSBI sequence outstanding — QNX binaries captured, E35; device TZ stack bit-identical to bb2droid's 3216 profile — E35; TZ reset counters 0) |
| Clock state at entry | PARTIAL (HFPLL0/1 running+locked, MODE 0x07; PLL8 status word 0 with decode unknown; AUX selects raw) |

## Next offline step (no device)

The second session closed the headline unknowns: PMIC part (PM8922), the three
critical rail voltages with RPM cross-checks, HFPLL entry state, watchdog
posture and the microSD idle rail value. What stays open is either out of
read-only scope or needs a reviewed decoder we don't have yet:

1. Full per-LDO voltage decode — needs the PM8921/8922 test-bank registers
   (bank-select WRITE) or the internal `npa_power_modes.xlsx`.
2. The Krait FTSMPS map disagreement (SAW2 `0x8C` vs PMIC `0x90`) — resolve by
   reading the SAW2/PM8922 documentation or observing a DVFS transition; not
   needed for the hand-off design, which inherits these rails untouched.
3. Reviewed decoders for the GCC PLL8 status word and the AUX clock-select
   values (recorded raw).
4. LVS rails — no reviewed addresses yet.
5. PMIC watchdog `0x2B1` = `0xC6` arm/pet/pause SSBI sequence — no reviewed
   decoder (mainline pm8921 drivers do not document it). The QNX-side binaries
   were captured read-only (`captures/q5-root-2026-12-08/proc-boot/`:
   `pmic_89xx.so`, `pwrd-qpmic.so`, `watchdog`; E35) — offline analysis is the
   next step. The TZ side needs no firmware move: the device's live TZ stack is
   bit-identical to bb2droid's Classic 3216 profile (E35).

None of these blocks a first console/RAM bring-up: the kernel inherits the rails
and clocks as BB10 leaves them, and the three rails that matter for inherited
state (VDD_DIG, HFPLL supplies, Krait rails live) are now evidenced.
