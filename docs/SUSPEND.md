# Suspend with both cores powered off

State of 2026-12-27, kernel 7.3.8 on the Q5 (`SQR100-3`, R094).

## What works

`echo freeze > /sys/power/state` (suspend-to-idle) switches both Krait cores off
through BB10's TrustZone and wakes on the RTC alarm. VERIFIED: more than 15 suspends
of 3 to 10 s, both cores off in each, no aborted entry.

Earlier notes said that BB10's TrustZone refuses the warm-boot and power-down calls.
That had never been tested, and it is wrong: TrustZone accepts both. BB10 itself
switches CPU1 off this way (2,523 times in one boot; CPU0 never).
Whether TrustZone allows the *cold* start of CPU1 is a different question, still
untested; we keep the park stub.

## How it is built

| Part | File |
| --- | --- |
| Warm-boot address and the power-down call | `kernel/rainier_pc.c`, `kernel/rainier_pc_smc.S` |
| cpuidle state `spc` | `kernel/patches/series-7.3.8/10-spm-power-collapse.patch` |
| Wi-Fi driver waits for its firmware load before it suspends | `.../11-brcmfmac-suspend-waits-for-firmware.patch` |
| Watchdog pet around suspend | `kernel/rainier_tzwdt.c` |
| Memory and main bus clock in suspend | `kernel/rainier_bus.c` |
| Test module (single collapse on one CPU, TrustZone counters) | `tools/hardware-probe/power-collapse/` |

- Set the warm-boot address: the legacy SCM buffer call with flags for both CPUs. The
  answer is checked, and without `accepted` in dmesg the state is not offered.
- Collapse: `smc` with r0 = `0x00402000` and r2 = 0 (L2 stays on). BB10 uses the same
  call. The SPM sequence is mainline's, identical to BB10's.
- `cpuidle_qcom_spm.spc_suspend` (default 1) uses it in suspend, `spc_idle` (default 0)
  also in the ordinary idle loop (not tested yet). `spc_done` and `spc_aborted` count
  per CPU.

## Things to know

- **TrustZone watchdog.** It resets the phone 577 to 600 s after the last pet, and the
  timer that pets it stands still in suspend. `rainier_tzwdt.c` pets right before and
  right after a suspend (not more often than every 30 s), so one sleep may last about
  400 s. Always set an RTC alarm for that.
- **Pocket mode.** `q5-pwrkeyd` suspends the phone in 400 s steps once Wi-Fi is off in
  the pocket (5 min), on battery and with no sound running. `0` in
  `/etc/rainier/pocket-suspend` turns this off. Battery readings go to
  `/var/log/q5-suspend.log`.
- **Screen.** Suspend changes the text console by default, and that switches a dark panel
  back on (VERIFIED: the panel came on at the first suspend of the night of 2026-12-27).
  The framebuffers set `skip_vt_switch` against it (VERIFIED: 3 suspends, panel off
  until the unblank after them). The backlight was off all that night; only the panel ran.
- **Panel off (`panel_off=1`, kernel #21).** On blank the driver switches the panel, its
  +/-5 V supply (LM3585) and the video off, as BB10 does, and programs the panel from
  reset on unblank (0.3 s). VERIFIED: 4 cycles, 3 of them short, one across 3 suspends;
  picture after a full cycle confirmed by eye with the same steps from userspace
  (`tools/hardware-probe/panel/q5-panel.py`). Two traps:
  - BB10 lets the panel dim the light (LM3585 register 1, bit 4). After a reset the
    panel's brightness is 0, so the picture is there but unlit until that bit is cleared
    (VERIFIED: 0 mA against 49 mA for the same brightness step).
  - Do not power the DSI PHY down with `pocket_stop=2`. In the start whose tests
    included it, the panel no longer heard high-speed packets, not even after a panel
    reset; in a fresh start without it, every restart worked. INFERRED: the replay
    lacks the PHY calibration.
- **Hang of 2026-12-27.** A suspend 0.2 s after a resume removed the Wi-Fi driver's bus
  while its firmware callback still ran; the callback oopsed and userspace stood still
  with the TrustZone watchdog still being petted, so the phone did not reset by itself.
  Patch 11 fixes this
  (VERIFIED: 8 suspends with no pause between them). `DPM_WATCHDOG` (40 s) and `PANIC_TIMEOUT` (10 s) now end a
  suspend that is stuck in a driver.
- Wi-Fi is powered off in suspend and loads its firmware again after it.
- An old BB10 alarm can keep the RTC busy: `echo 0 > /sys/class/rtc/rtc0/wakealarm` first.

## Battery current

VERIFIED 2026-12-27 while charging over USB: panel blanked, Wi-Fi off, 22 s per
step, three rounds, the MAX17047's own average (it keeps running in suspend). The
charger's input is limited, so a lower load shows as a higher charging current.

| State | Charging current, rounds 1 to 3 (mA) |
| --- | --- |
| Awake, idle | 345, 357, 355 |
| Suspend, cores in WFI (`spc_suspend=0`) | 337, 339, 339 |
| Suspend, cores off | 399, 399, 399 |

Core power-off is worth about 60 mA against suspend without it, and about 45 mA against
idle. Each suspend figure includes 1 to 2 s of waking up. 

On battery (2026-12-27, panel blanked, Wi-Fi off, 40 s per step, two rounds): awake and
idle 177 and 181 mA, suspend 126 and 127 mA. The gauge averages over about 11 s
(VERIFIED from its decay after a wake), so the suspend figure still holds some of the
wake-up; the true value is between 100 and 125 mA (INFERRED).

**A whole night in the pocket mode** (2026-12-27, kernel #17, memory at 133 MHz, panel
on by mistake, backlight and Wi-Fi off): 03:10 to 09:38, 6.46 h, 683.5 mAh by the coulomb
counter, 58 to 15 %. That is 105.7 mA or 391 mW on average, about 16.5 h from a full
charge (1,751 mAh). 61 sleeps, asleep 99.5 % of the time, no reset, no failed suspend.

With the panel off (kernel #18): 21.5 mAh in 797 s, 97 mA, about 18 h from a full charge.

With the panel and its supply switched off (`panel_off=1`, kernel #21): 46.5 mAh in 2,159 s
(11:28 to 12:04), 77.5 mA or about 290 mW, 10 suspends since the start, 0 failed. That is
about 22 h from a full charge (one stretch of 36 minutes). So the panel and its supply
are worth roughly 60 to 70 mW in suspend, not the 252 mW that Boot #32 showed awake.

**Power button** (VERIFIED on battery, 2 of 2): one short press ends the suspend, and the
screen is on 0.4 s after the wake. An RTC wake in between leaves the panel dark.

What else was tried in suspend, while charging:

| Change | Effect |
| --- | --- |
| Memory (EBI1) and apps fabric 492 to 133 MHz | about 12 mA less (1 clean round) |
| CPU clock 384 instead of 1242 MHz | none |
| Bluetooth off | none |

BB10 leaves EBI1 and the apps fabric at 492 MHz (read from the RPM's status page) and
no Linux driver votes for them. In idle the lower clock saves nothing.

## What is left

Read on 2026-12-27 with the phone awake (kernel #21): the GPU's power block is on although
nothing uses it (`GFX3D_GFS_CTL` 0x11f), the MDP block is on too, the other multimedia blocks
are off. RPM: apps fabric and EBI1 492 MHz, MM fabric 222, system fabric 133, Daytona and
CFPB 64. Switching the GPU block off is worth about 2 mA (VERIFIED on the charger, awake,
4 pairs of 10 s: 349 to 350 against 351 to 352 mA). Not built in yet.

## L2 off and the RPM's sleep set (kernel #24, `kernel/rainier_sleep.c`)

`/sys/module/rainier_sleep/parameters/level`: 0 cores only, 1 also the L2's logic (GDHS,
contents kept), 2 also the RPM's sleep set, 3 also both crystals (default). `bad` counts a core that did not take
its sequence; it then sleeps on its own.

| Step, compared by the charging current, 40 s each | Saves (VERIFIED) |
| --- | --- |
| L2 logic off | about 4 mA |
| Sleep set, buses and memory at 133 MHz | about 2 mA more than the cores alone |
| L2 off, sleep set, buses and memory clock off | about 10 mA in total |

On battery (pocket mode, 16:37 to 17:01, 4 suspends, 0 failed): 23.5 mAh in 1,449 s, 58.4 mA
at 4.26 V, 249 mW. The test before (kernel #21) was 77.5 mA at 3.76 V, 291 mW, so this is
about 15 % less. Compare the power: the battery was nearly full this time. At its average
voltage of about 3.8 V that is about 65 mA, or 27 h from a full charge (INFERRED). Pocket
mode keeps Wi-Fi up for the first 5 minutes and only then suspends (about 170 mA). 15 of 15 suspends came back from a fresh start,
64 MB of memory unchanged.

- The RPM applies the sleep set only when both cores and the L2 have told it (SPM command
  07). VERIFIED from the RPM's log. With one core missing nothing changes.
- The cores and the L2 have to run from PLL8 (384 MHz) by then: `opp-suspend` in the DTS.
- **A core's SAW sequence table may only be touched by that core.** Read from the other
  core while its owner idles, it returns shifted words; from the core itself 400 of 400 reads
  were good (VERIFIED). Kernel #22 wrote both tables from one core at boot and hung in its
  first suspend. That this was the cause is INFERRED: kernel #24, where each core writes and
  checks its own table, does not hang.
- The RPM's log is at 0x0010C000 (32-byte records), its sleep counters at 0x0010DD04
  ("xo shutdown", "vdd min"). Reading them is safe.

**Crystals** (level 3, the default since kernel #25). Releasing PXO alone or CXO alone always
worked. With both released the phone hung twice, and no watchdog reset it; the notes in RAM
showed that it had woken and hung afterwards. The HFPLLs have to be stopped before and
started again right after the wake. Since then every suspend came back (VERIFIED: 28 with the
test module, 16 with the kernel, 64 MB of memory unchanged). The MPM watches the PMIC's interrupt
(TLMM 104 = MPM pin 5): the RTC and the power button both wake the phone. With the display
scanning out the kernel stays at level 2.

Since kernel #33 the display is checked twice, before the sleep set is made and again when the
second core goes down. If it came on in between, the L2 stays on, the RPM keeps the active set
and `busy` counts it. `rainier_fb_scanout_off()` also reads the timing generator, because unblank
starts it before it clears `blank_level`. Six suspends with the screen off reached level 3 and
one with it on level 2, `busy` 0 (VERIFIED). The race itself was not provoked.

On battery (pocket mode, 17:25 to 18:13, 8 suspends, 0 failed): 21.5 mAh in 2,843 s, 27 mA
at 4.25 V, **116 mW**, after 249 mW with the crystals on and 291 mW before that. That is
about 57 h from a full charge (INFERRED from one stretch of 47 minutes). The RPM counted
the crystals off nearly all of that time. "vdd min" is still 0: the sleep set keeps BB10's active
voltages. Lowering them is the next step (UNKNOWN what it saves).

**Traps**

- `echo freeze` while Xorg is still starting waits forever for the VT switch. Give the
  desktop about a minute after a start.
- The console log in RAM only holds what passes `loglevel=3`. For a hang, set `dmesg -n 8`
  and `console_suspend` to N first. Check the time stamp of a crash record: an old one stays.
- On BB10, run `pathtrust` on a tool before the first start after every boot. Otherwise BB10
  blocks it until the next restart, and Start Linux needs the same tools.
