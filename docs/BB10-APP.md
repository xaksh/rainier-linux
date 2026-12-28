# Starting Linux from the phone alone (BB10 app)

`bb10-app/` is an app for BB10. Its **Start Linux** button does the whole handoff
on the phone, with a kernel stored on the microSD card, so no computer is needed.
**Check only** does everything except the jump.

> **Status 2026-12-28: works.** Build 5 started Linux on the Q5 from the app, with
> the release kernel #35 from the microSD card and temporary files only in RAM.

## Install

```bash
bash scripts/build-bb10-app.sh           # in WSL: tests, then start-linux.bar
bash scripts/install-bb10-app.sh card    # phone runs Linux
bash scripts/install-bb10-app.sh app     # phone runs BB10
```

Restart the phone after replacing an installed version. Without that, BB10 refused to
start a changed tool ("Operation not permitted") although `pathtrust -t` called it
trusted (VERIFIED: seen with two builds, gone after a full restart).

## What the PC did, and who does it now

| Step of `fire-q5-handoff.sh` | In the app |
| --- | --- |
| root shell over USB SSH | `/base/bin/__root`, AutoRoot's root shell for apps (`/var/rootdata/use.root`) |
| copy the bundle to `/dev/shmem`, use the tools of this app | the bundle comes from `linux/rainier-boot.bundle` on the card's first partition |
| `pathtrust` before the first start | the same |
| reserve preserved memory | the same |
| wait for BB10's watchdog pet, export until `token=MATCH` | the same, with a countdown on the screen; it exports at the pet itself |
| "tap the Power button" | the app keeps the screen on, and stops if it is not in front any more |
| fire | the same `handoff-loader` command, after its own `--check` |

`start-linux.sh` runs as root and gets its orders through a pipe. When the app is
closed or cancelled the pipe breaks and the script ends. The jump needs the word
`fire`, which the app sends only after a 5 second countdown while it is in front.

Nothing is written to the internal storage except the app itself, by BB10's own
installer. The script writes to RAM and to `linux/last-start.log` on the card.

The card is writable by any BB10 app with access to shared files, so such an app
could replace the kernel. On this rooted phone it could also use `__root` itself.

## Files of this phone's BB10

Linux needs the Wi-Fi firmware and settings, the Bluetooth firmware and the library with the
rear camera's patch from BB10. They may not be passed on, so no release has them. Since build 5
the app copies them from the phone it runs on to `linux/bb10-*` on the card, once, also with
**Check only**. `q5-card-setup` in Linux puts them in place at the next start. A file that is
not found does not stop the start; that part then does not work in Linux.

Build 5 also stops on any phone that is not an MSM8960 Q5 board `R094` (the SQR100-3).

## `/tmp` is not RAM

VERIFIED on the Q5, 2026-12-25: after a start of BB10 `/tmp` is a link to `/dev/shmem`,
which is RAM and has no folders (`mkdir /tmp/x` fails). `mkdir -p /tmp/x` instead makes
a real `/tmp/x` on the internal storage (`df -n`: `/dev/emmc/user0`, qnx6), and from then
on everything written to `/tmp` goes there. The scripts of this repository did that until
this date. So nothing here uses `/tmp` on BB10 any more:

- data goes to `/dev/shmem/rainier-*`. It has no `fsync` (ENOSYS), which
  `build-q5-bb10-tools.sh` makes `tzwdt-state` accept;
- BB10 refuses to run programs from `/dev/shmem`, even after `pathtrust`, so the tools
  run from the app's folder. `type="Qnx/Elf"` in `bar-descriptor.xml` makes them executable.

## Evidence

- VERIFIED on the PC: screens and state logic (`bb10-app/test/uitest.c`), and
  `start-linux.sh` against stand-in tools in two relatives of BB10's shell
  (`bb10-app/test/script-test.sh`).
- VERIFIED on the Q5: the app gets root through `__root`; window and buttons work;
  `handoff-loader --check` passes as a child of the app, so it has the rights and the
  memory (build 1, `HANDOFF-CHECK-OK`).
- VERIFIED on the Q5: the installer may not read a package on the microSD card
  (`failure 533`), but takes it from `/dev/shmem`.
- VERIFIED on the Q5 (build 4): the real start. The app fired and Linux answered over
  USB within about 20 s, with both cores and its first watchdog pet done.
- VERIFIED on the Q5: a check that waited 280 s for the pet ran to its end with the app
  in front the whole time.
- VERIFIED on the Q5, 2026-12-28 (build 5, installed with the release's `install-app.bat`): the app
  copied all four files, byte for byte the ones Linux used before, and started kernel #35.
- VERIFIED on the PC only: the app stops on another model.
- UNKNOWN: a wait of the full eight minutes.
