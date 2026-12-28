# Wi-Fi on the Q5

BCM4334 on SDCC4 (`121c0000.mmc`), driver `brcmfmac`, controller driver `mmci` in PIO at
24 MHz, 4 bits. 2.4 GHz only. All measurements here are from 2026-12-27 unless noted.

## What works, and what was wrong

| Part | State |
|---|---|
| Chip and firmware | as intended; the same firmware file as BB10 uses |
| Controller driver | **our side was wrong**, fixed in kernel #31 (patches 12 to 15) |
| Board file | **our side was wrong**: the one for the LTE models, corrected |
| Address after a suspend | **our side was wrong**: `dhcpcd` ended with the card, corrected in `wifi-up` |
| Recovery after a freeze | **our side was wrong**: never ran in the first 5 minutes, corrected in `wifi-watchdog` |
| Short dropouts | see "Dropouts" below |

## The freeze during long downloads

Seen since the first Wi-Fi boots: status `0x200`, `RXHEADER FAILED: -70`, then
`failed backplane access over SDIO, halting operation`.

- **VERIFIED:** `0x200` is `MCI_STARTBITERR` (not all data lines showed a start bit), **not** an
  overrun as older notes here say (HANDOFF-PHASE4 sections 10 and 11).
- **VERIFIED:** Qualcomm's `msm_sdcc` ends an SDIO write only when the card is done
  (`AUTO_PROG_DONE`, bit 19 of the data control register; `PROGDONE`, bit 23 of the status).
  Mainline `mmci` has nothing like it for this variant.
- **VERIFIED:** with that wait (patch 15) the flag did not come up once in about 2 GB, both ways
  and at the same time. The five kernels before it froze or hung within about 100 MB.
- **INFERRED:** a card holds DAT0 low while it takes in a write. The next read was started into
  that, took the busy line for a start bit, and left the chip in the middle of a transfer.

| Kernel | Change | Result |
|---|---|---|
| #25 | none | 2 of 2 downloads froze, after about 63 and 20 MB |
| #26 | flag ignored, reset after errors | 62 MB, then the phone hung |
| #27 | patch 12: reset after errors only | froze after about 57 MB |
| #28 | plus patch 13: `RX_DATA_PEND` on reads | froze after about 26 MB |
| #29 | plus first form of patch 14: flag not fatal | the phone hung in the first download |
| #30 | patch 14: flag looked at once per request | no hang, froze after about 20 MB |
| #31 | plus patch 15: wait after SDIO writes | about 2 GB without an error |

Patches 12 to 14 did not cure it alone. They stay as the safety net: an error no longer hangs the
phone. Whether patch 15 would be enough without them is not tested.

Speed on #31 with a strong signal (-36 to -43 dBm): down up to 5.8 MB/s, up
2.8 MB/s. The 600 KB/s in older notes is out of date.

The same driver serves the microSD card. Checked: start, a full read of the libraries, five
suspends, no storage errors.

## Board file

BB10 picks the file by model and board: `/var/wlan/bcm_cfg.ini` points to
`bcm_cfg_bcm4334_rainierHSPA_8.ini` on the SQR100-3 (**VERIFIED** on BB10). We installed
`rainierROW_8`, for the LTE models. They differ in `boardflags` (`0x10081801`, ROW `0x10081a01`)
and `muxenab=0x2`, which only ROW has. One short run with each showed no difference in speed or
loss. **HYPOTHESIS:** the extra flag is LTE coexistence, which this phone has no modem for.

## Address

- A suspend or chip reset removes `wlan0`. `dhcpcd wlan0` then ends for good and the phone stays
  connected without an address (**VERIFIED**). `wifi-up` now starts it for the whole system
  (`--allowinterfaces wlan0`), with `--nodev`, since there is no udev to wait for.
- The stable MAC goes into `brcmfmac4334-sdio.blackberry,rainier.txt`, so it survives a suspend.
- **VERIFIED:** five suspends on #31, network back after 10 to 11 s each time.
- A chip reset (`sdio-reset`) takes 27 s now. On a frozen chip it took 2 min 19 s.

## Dropouts

On 2026-12-25 the phone lost the network for seconds at a time while connected: 19 gaps in a bad
10 minutes, the longest 17 s, with quiet stretches of about 9 minutes between.

- **VERIFIED:** they are a separate problem from the freeze. On #31 with the corrected board file
  there was none for 35 minutes, then a bad spell from 23:05 on 2026-12-27, longest gap 467 s, with
  a good signal and no driver error.
- **VERIFIED:** in that spell nothing the router sent as 802.11n arrived, and 802.11g lost nothing.
  Switched twice each way within three minutes (`nmode` 0 and 1 in the firmware): 100 % loss on n,
  0 % on g, at 2.3 MB/s down and 2.0 MB/s up. Beacons (9.8/s) and the router's requests to send
  arrive in both.
- **VERIFIED:** power save off, Bluetooth off, 20 MHz only, no short guard interval and no
  aggregation (`ampdu` 0) did not help on 802.11n.
- **VERIFIED:** overnight on 2026-12-28 (00:08 to 09:05, 2 pings a second to the router), 49 runs of
  10 minutes on g answered 58800 of 58800, longest gap 0.6 s. Of 49 checks of 40 s on n, 32 were
  clean, 7 lost replies (longest gap 41 s, the whole check) and 10 did not run: ping ended at once,
  cause not checked. All bad checks were before 04:06; after that n was clean too.
- **VERIFIED:** the same night the count of unreadable frame headers (`badplcp`, during g) averaged
  44/s before 04:10 and 20/s after, when n became clean. Five n checks were clean at 37 to 47/s too,
  so the noise alone does not decide it. Signal -39 against -35 dBm. One other network is on the
  router's channel and a 40 MHz one overlaps it.
- **Workaround, VERIFIED on kernel #32 (2026-12-28):** patch 16 switches the chip to g at each start
  (`brcmfmac.nmode=1` brings n back). After a restart and after a suspend it was on g, with 60 of 60
  and 40 of 40 pings answered, 1.8 to 2.2 MB/s down and no driver error. No long run on #32 yet.
- HYPOTHESIS: interference spoils the 802.11n frames. Test: router on channel 1 for some evenings.
- UNKNOWN: why it comes and goes, and whether router or phone is at fault.
- The first download after a start was slow four times (40 to 290 kB/s for one to two minutes).
  After a chip reset it was not (4 to 6 MB/s at once). Cause UNKNOWN.

Measurements from 2026-12-25, on the old kernel, are at the end of [AUDIO-ROADMAP.md](AUDIO-ROADMAP.md).

## Testing

`scripts/q5-wifi-watch.py SECONDS` on the phone logs loss and firmware counters to
`/root/wifi-watch.log`. For a full log after a hang run `dmesg -n 8` first: the kernel starts with
`quiet loglevel=3`, and the crash memory only keeps what the console prints.
