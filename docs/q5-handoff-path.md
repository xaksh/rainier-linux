# Q5 handoff path · 8 December 2026

Status review of `rainier-linux` and the next step toward a first native Linux boot on the SQR100-3 (R094 Rev 14). Nothing in this pass touched the handset.

> **Correction (2026-12-08, later read-only sessions — E34/E35/E36):** the status
> table above predates those sessions (a root shell is now available, the RAM
> banks are measured, recovery is verified — see `q5-root-findings.md`).
> **The handset now runs 10.3.3.3216:** the operator's rooting procedure
> upgraded the OS (pre-root it reported 10.3.2.2639, E01/E21; live discovery
> re-run 2026-12-08 13:35 UTC — E36). Its live `/proc/boot/bide-msm8x60`
> (99,874 B, sha256 3e5cf92e…) and `/proc/boot/trustzone-msm8x60` (49,980 B,
> sha256 b36192c3…) are bit-identical to the Classic 3216 profile (E35,
> consistent with E31), so bb2droid's TZ-watchdog handling applies to this
> handset as-is — proposed step 2 is done and the firmware question is closed.
> The AP-watchdog address question is also settled (E34): the real block is
> `0x0208A000` (APCS layout) via mainline `cpu-offset`; `rainier_wdt.c` was
> fixed to follow mainline addressing and QEMU-proven. Open: current radio
> version/provenance, the post-reflash root mechanism, and 3216-archive
> recovery validation.

## Where the project stands

| Area | State |
| --- | --- |
| Unit identity | VERIFIED: SQR100-3, R094 Rev 14, MSM8960 v3. OS: 10.3.2.2639 (build 857461) pre-root → **10.3.3.3216** current (E36, 2026-12-08); radio 10.3.2.2640 pre-root → **10.3.3.3217** current (E37); root via AutoRoot V4 on the stock 3216 archive |
| Emulator track (M4) | Done. Linux 6.12.27 + BusyBox boots on QEMU VExpress-A9; `make test` passes (7 host tests + shell smoke test) |
| Kernel baseline (M3) | Done. Upstream Linux 7.3.8 chosen; reference MSM8960 kernel and DTBs build; R094 skeleton DTS compiles (GSBI9 UART, SDCC disabled, no memory node) |
| Firmware (M2) | 10.3.2.2639 autoloader on disk (pre-root OS; hashed, IFS decoded, 662 entries). The installed OS is now 10.3.3.3216 (E36) — the matching recovery candidate is the 3216 archive (E31; radio-provenance flag open) |
| Memory map | Blocked. `pidin syspage=asinfo` as `devuser` returns "Operation not permitted" |
| Entry into Linux | Blocked. No way to run privileged code on the stock Q5 |
| Recovery | VERIFIED (E32, 2026-12-08): an armed watchdog reset a frozen handset to healthy stock BB10 unassisted |

Every remaining blocker (RAM map, register state, watchdogs, the handoff itself) needs **root on BB10**. That is the one gate between this project and a first boot.

## New findings from this pass

1. **The Q5 and the Classic run the same BB10 boot image.** The 10.3.2.2639 IFS that boots the Q5 also carries the Classic's board configs (`dalconfig-classicatt/na/row/vzw.so`, `led-classic`, `qpmic_nrb-classic.conf`) next to `r092/r093/r094`. The OS image is selected per board at runtime, not per model. (VERIFIED from the extracted IFS.)
2. **bb2droid's TrustZone-watchdog profile is tied to the binaries, not the phone model.** It checks `/proc/boot/bide-msm8x60` and `/proc/boot/trustzone-msm8x60` by size and SHA-256. On 10.3.2.2639 those are 95,770 and 45,884 bytes, so they do **not** match the Classic 10.3.3.3216 profile (99,874 and 49,980). (VERIFIED, `check-bb2droid-tz-profile.sh`.) *Correction (E35): that 2639 control was the Q10/SQN100 archive — this handset's own live binaries are 99,874/49,980 and match the 3216 profile bit-for-bit; see the banner.*
3. **So a Q5 on 10.3.3.3216 would probably run exactly the binaries bb2droid already profiled.** That would let the hardest part of their port, the TrustZone watchdog, carry over unchanged. (INFERRED from 1 and 2. Confirm by running the check script on a Q5 10.3.3.3216 autoloader's IFS, offline.) *Superseded by E35/E36: the handset runs the 3216 build (the rooting procedure upgraded it) and carries those exact binaries.*
4. **The serial console route lines up.** bb2droid's Classic table puts the serial console on GSBI9 UART (GPIO 93 TX / 94 RX, `0x1a100000`). The R094 stock config and the Rainier DTS already point at GSBI9. (INFERRED for R094 pins; still needs the board check.)

## Proposed path

1. **Offline:** obtain the official Q5 (SQN100-1-2-3-4-5 family) 10.3.3.3216 autoloader, extract its IFS with the existing `ifs-inventory` tool, run `check-bb2droid-tz-profile.sh`. A MATCH means the Classic TrustZone profile applies as-is.
   **DONE 2026-12-08: MATCH.** The on-disk 3216 autoloader's startup IFS carries both TZ programs bit-identical to the Classic 3216 profile (sizes and SHA-256s equal; 2639 control mismatches as documented). The archive carries SQR100-3/rainierHSPA/10.3.3.3216 markers in the OS component. One flag: the expected radio version string was not found in the radio component's range — verify radio provenance before any flash. See research-log E31.
2. **On the phone, needs your approval:** back up the Q5, update it to 10.3.3.3216, and root it with AutoRoot v4 via `bb10mt` (the same procedure bb2droid documents). This reflashes the OS partition and **wipes the phone**. It does not touch the boot loader or the radio calibration.
   **DONE (operator, 2026-12-08): the handset is on 10.3.3.3216 — the rooting procedure itself upgraded the OS (E36) — and the live TZ stack matches bb2droid's profile (E35). Confirmed (E37): radio 10.3.3.3217; the upgrade used the stock 3216 archive; root via AutoRoot V4.** Remaining firmware-scope items: the bb10mt radio-container inspection of the 3216 archive (resolves E31's raw-grep flag — externally attributed to LZO compression; recovery-documentation item, not a gate); anti-rollback reportedly makes a downgrade to 2639 one-way (external claim, UNVERIFIED); autostart host app + stock process names still need Q5-specific identification (model scope, not build scope).
3. **Read-only on the rooted phone:** `tools/ram-map`, `pmem-object list`, `physmem-read wdt/pmicwd`, `tools/register-dump`. This fills the R094 memory map and fills a `devices/q5` profile.
4. **Loader self-tests and payload-only runs** that reset straight back into BB10, then a minimal kernel to a BusyBox shell on the RAM console.

## Files

- `tools/firmware-inventory/check-bb2droid-tz-profile.sh`: offline comparison (copied into the repo)
- `docs/q5-handoff-path.md`: this note (copied into the repo)
