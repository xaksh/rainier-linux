# Host-Side Command Reference (cmd.exe + WSL)

Exact, working invocations from the development host — Windows `cmd.exe` is the
active shell; kernel builds run under **WSL Ubuntu-24.04**. `docs/STAGING.md`
documents the flow in bash; this page records the forms that actually run from
this host, including the quoting that survives `cmd.exe /d /s /c`.

Repo root (WSL view):
`/mnt/c/path/to/rainier-linux`

Quoting rules of thumb:

- `cmd.exe` only protects `&`, `>`, `|`, `(`, `)` **inside double quotes**.
- Inside a `wsl ... bash -lc "..."` blob, single-quote the repo path (spaces).
- `wsl -d Ubuntu-24.04 -e bash -lc "<blob>"` runs bash directly (`-e` avoids
  default-shell re-parsing); the whole blob is one double-quoted cmd argument.

## 1. Reachability & waiting

```bat
ping -n 3 -w 2000 169.254.0.1        (BB10 up — TTL 255)
ping -n 3 -w 2000 172.16.42.1        (Linux up — TTL 64)
ping -n 18 127.0.0.1 >nul && ping -n 3 -w 2000 172.16.42.1   (wait ~18 s, then probe)
```

- Both IPs dark ~1 min after a handoff = the kernel hung before USB came up;
  the TZ watchdog bounces the handset to BB10 (PMIC WDT is disarmed by
  `rainier.tft=off`, writing `0x2B1=0x46`). Go to §8 before re-firing.
- Authoritative reset detection on BB10: `ssh bbq5 "pidin syspage=qtime"` —
  the `qtime boot:` timestamp changes across reboots (the `date` output and
  the resetcause word at `0x2A03F008` are unreliable).

## 2. SSH access

- BB10 (QNX root shell over USB NCM): `ssh bbq5 "<remote command>"`
- Linux (key-based, non-interactive): `ssh root@172.16.42.1 "<remote command>"`
  (also `root@<phone-wifi-ip>` over the home LAN when Wi-Fi is up)

## 3. Kernel build + bundle pack (WSL)

```bat
wsl -d Ubuntu-24.04 -e bash -lc "cd '/mnt/c/path/to/rainier-linux' && bash scripts/build-sysadmin-kernel.sh && bash scripts/pack-q5-bundle.sh"
```

- Allow up to 10 min (incremental builds ~1–4 min). Exit 0 = good.
- Outputs: `artifacts/rainier-sysadmin/zImage-dtb` and
  `artifacts/rainier-sysadmin/bb10/rainier-boot.bundle` (sha256 printed).
- The build script verifies every mandatory `CONFIG_` symbol and prints
  `MISSING:` lines on failure; a `BUILD_BUG_ON` violation fails the build.
- Kernel cmdline knobs live in `CMDLINE` inside `scripts/pack-q5-bundle.sh`
  (e.g. `rainier.audio=state`); ATAGs are rebuilt from it every pack.

**Linux already running with kexec?** Skip sections 4 to 6: `bash scripts/kexec-q5.sh`
in WSL copies the new kernel and its modules and restarts into it in about 16 s.
See [KEXEC.md](KEXEC.md).

## 4. Stage on BB10 (repeat after EVERY BB10 boot)

**Do not use `/tmp` on BB10.** It starts as a link to RAM, but a folder made below it
lands on the internal storage (`/dev/emmc/user0`; VERIFIED 2026-12-25 with `df -n`).
Data goes to `/dev/shmem`. BB10 refuses to run programs from there, so the tools are
those of the installed Start Linux app ([BB10-APP.md](BB10-APP.md)).

In the commands below `$APP` stands for
`/apps/org.rainierlinux.startlinux.testDev__startlinuxc0c444c4/native`; write it out.
`scripts/fire-q5-handoff.sh` does sections 4 to 6 by itself.

```bat
ssh bbq5 "/proc/boot/pathtrust '!$APP/pmem-object' && /proc/boot/pathtrust '!$APP/tzwdt-state' && /proc/boot/pathtrust '!$APP/handoff-loader'"
ssh bbq5 "cat > /dev/shmem/rainier-boot.bundle" < "artifacts\rainier-sysadmin\bb10\rainier-boot.bundle"
```

- **pathtrust each binary BEFORE its first execution** — executing first makes
  QNX cache `Operation not permitted` for that path until it is copied to a
  fresh filename.
- The bundle is data (the loader verifies its checksum at fire time); only the
  three executables need pathtrust.

## 5. Reserve preserved memory + export the TZ watchdog state

```bat
ssh bbq5 "$APP/pmem-object reserve bb2droid_trace 80000 && $APP/pmem-object reserve bb2droid_park 1000"
ssh bbq5 "$APP/tzwdt-state export /dev/shmem/rainier-tzwdt.state"
```

- Reserves must end `PMEM RESULT rc=0 RESERVED` (×2).
- The export must end `TZWDT RESULT rc=0 EXPORTED` **and `token=MATCH`** —
  that is the fireable state. **The loader refuses a `token=UNVERIFIED`
  export** with `rc=3 REFUSED-TZ-STATE` / `parse: EXPORT-TZBUF-CHECK`
  (Boot #48, 2026-12-16: a first fire on a UNVERIFIED export was refused; the
  re-export after the pet — `token=MATCH` — fired cleanly).
- Why `MATCH` only lands right after a pet: the export cross-checks the
  counter against the tzbuf's *last* SCM entry. bide's stock pet (every
  480 s) is SCM `id=0x0003f840`; immediately after it, that is the last entry
  → `check tzbuf: MATCH`. At other points in the cycle the last entry is some
  other SCM (e.g. `id=0x0003f802`) → `check tzbuf: UNAVAILABLE` →
  `token=UNVERIFIED`. (An earlier revision of this page called UNVERIFIED
  "the normal steady state, fireable" — that was a misdiagnosis; the loader
  does gate on it. The counter + 16 pet tokens come from bide's
  `/proc/<pid>/as` — the reliable source.)
- `left_s` = seconds until bide's next stock pet. It counts down from ~480;
  the pet resets it and advances the counter by 1.
- **Fire procedure:** export → if `token=MATCH` and `left_s > 60`, fire now,
  promptly (so the pet is still the last SCM entry and the counter has not
  moved). If `token=UNVERIFIED`, read `left_s`, wait `left_s + ~5 s` for the
  pet, re-export (it lands `token=MATCH` with `left_s` back near ~480), then
  fire within the first minute after the pet. The loader re-reads the counter
  at fire time (`REFUSED-TZ-COUNTER` if stale) and enforces
  `left_s ≥ --min-left-s` (`tz_left_check`); a stale or UNVERIFIED export is
  always a clean abort, never a watchdog bite.

## 6. Fire the handoff (Boot N)

Ask the user to **tap the Power button** on the handset right before firing
(the panel/LM3585 do not re-light from a PPS wakeup message), then:

```bat
ssh bbq5 "(dd if=/dev/emmc/sd0 of=/dev/null bs=65536 count=4096 >/dev/null 2>&1 &) && sleep 1 && $APP/handoff-loader handoff --min-left-s 60 --blob /dev/shmem/rainier-boot.bundle --pmem-base 0xbfefb000 --park-base 0xbff7b000 --tzwdt-state /dev/shmem/rainier-tzwdt.state"
```

Success looks like: blob `header check: OK` with the checksum/id from the pack
step, `tzbuf_check=MATCH`, calibration `suspect=0`, `park page written`,
`t1 READY`, then `client_loop: send disconnect: Connection reset` with
**exit code 255 — that is success** (CPU0 jumped to Linux; the SSH session
drops with it).

Then wait ~15–20 s and probe `172.16.42.1` (§1).

## 7. Post-boot verification (Linux side)

```bat
ssh root@172.16.42.1 "uname -a; nproc; cat /sys/devices/platform/rainier-tz-wdt/stats; dmesg | tail -20"
```

- Expect `nproc` = 2, tz stats `state=petting ... ok=1+`, and your probe's
  output in dmesg (e.g. lines tagged `rainier-audio:`).
- Reboot back to BB10: hold Power ≥3 s (clean path).

### Speaker test (one command, one boot)

```bat
wsl -d Ubuntu-24.04 -e bash -lc "cd '/mnt/c/path/to/rainier-linux' && bash scripts/q5-audio-test.sh"
```

Copies `scripts/q5-tone.py` over, plays quiet tones first, and saves dmesg, PCM
and DAPM state to `artifacts/rainier-sysadmin/audio-test-<time>/`. If it plays
nothing, that folder is what is needed; there is no need to boot again first.

## 8. Post-mortem: dump ramoops from BB10 (before re-firing)

The ramoops region `0xbff3b000..0xbff7b000` (256 KiB) survives warm resets;
layout: `[record 0xC000 @ 0xbff3b000][console 0x30000][pmsg 0x4000]`.
`pmem-object read` caps at 0x1000 per call, so dump all 64 chunks (offsets
`0`..`3f000`, hex, step `0x1000`) — requires §4 staged:

```bat
ssh bbq5 "for a in 0 1000 2000 3000 4000 5000 6000 7000 8000 9000 a000 b000 c000 d000 e000 f000 10000 11000 12000 13000 14000 15000 16000 17000 18000 19000 1a000 1b000 1c000 1d000 1e000 1f000 20000 21000 22000 23000 24000 25000 26000 27000 28000 29000 2a000 2b000 2c000 2d000 2e000 2f000 30000 31000 32000 33000 34000 35000 36000 37000 38000 39000 3a000 3b000 3c000 3d000 3e000 3f000; do $APP/pmem-object read pa:bff3b000:40000 $a 1000; done" > artifacts\rainier-sysadmin\bb10\ramoops-bootNN-dump.txt
```

Rename `bootNN` per crashed boot (e.g. `ramoops-boot42-dump.txt`).

## 9. Decode the crashed boot's dmesg record (WSL)

The record zone at offset 0 is
`[12B persistent_ram hdr: sig/start/size][24B "====epoch.us-C\n" hdr][raw-deflate dmesg]`.
`artifacts/rainier-sysadmin/decode42.py` parses the hex dump and inflates
(zlib `winbits=-15`):

```bat
wsl -d Ubuntu-24.04 -e python3 "/mnt/c/path/to/rainier-linux/artifacts/rainier-sysadmin/decode42.py" "<dump.txt>" "<out-dmesg.txt>"
```

- A clean next Linux boot may not list the old record in `/sys/fs/pstore`
  even though the data is intact — the raw dump + this decoder is the
  reliable path (proven on Boot #42, 2026-12-16).

## Gotchas (quick list)

- `Connection reset` + exit 255 from §6 = **success**, not failure.
- BB10 `/tmp/<folder>` is internal storage, `/dev/shmem` is RAM: re-stage there and
  pathtrust after every BB10 boot.
- pathtrust before first execution of each binary (else QNX caches denial).
- tzwdt export `token=UNVERIFIED` (or `left_s < 60`) → wait for bide's pet,
  re-export until `token=MATCH`, then fire promptly (the loader refuses
  UNVERIFIED with `REFUSED-TZ-STATE`; see §5).
- WSL paths contain spaces → single-quote inside the double-quoted `-lc` blob.
- Never probe raw `0x0200A000` (per-CPU AP-WDT alias) or any block whose
  clock state is unknown — see the AGENTS.md hard rules.