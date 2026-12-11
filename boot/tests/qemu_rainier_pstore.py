"""Prove the persistent RAM console (ramoops) survives a reset — capture, no serial.

Design: instead of a UART cable, write the kernel console into a fixed RAM
region that survives a warm reset, then read the Linux boot log back after the
phone resets to BB10. This is how bb2droid captures its boot. This test proves
the mechanism end to end against the real device-profile kernel:

  - It boots the device zImage with a device tree that carries the same
    `ramoops` reserved-memory node as the first-boot DTB, injected into QEMU's
    own virt tree so it boots on the emulator.
  - Phase 1 (first boot): the two-phase PID 1 (boot/probe/pstore_probe.c) writes
    a unique marker into the kernel log and triggers a WARM reset.
  - Phase 2 (after the reset, same guest RAM): the kernel's ramoops surfaces the
    previous boot's console through pstore; the probe reads it back and confirms
    the marker is present.

A PASS means console text written before a reset was recovered from RAM
afterwards with no serial link. (QEMU preserves guest RAM across a guest reset,
mirroring a warm reset on the handset; a cold battery-pull would lose it — see
docs/rainier-ramconsole.md.)
"""

import os
from pathlib import Path
import re
import secrets
import subprocess
import tempfile
import time

PASS = b"across warm reset: PASS"
FAIL = b"not recovered: FAIL"


def build_injected_dtb(work):
    virt = work / "virt.dtb"
    subprocess.run(["qemu-system-arm", "-machine", f"virt,highmem=off,dumpdtb={virt}",
                    "-cpu", "cortex-a15", "-smp", "2", "-m", "2G", "-nographic"],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    dts = work / "virt.dts"
    subprocess.run(["dtc", "-I", "dtb", "-O", "dts", "-o", str(dts), str(virt)],
                   check=True, stderr=subprocess.DEVNULL)
    node = (
        "\treserved-memory {\n"
        "\t\t#address-cells = <0x02>;\n\t\t#size-cells = <0x02>;\n\t\tranges;\n"
        "\t\tramoops@bf000000 {\n"
        "\t\t\tcompatible = \"ramoops\";\n"
        "\t\t\treg = <0x00 0xbf000000 0x00 0x100000>;\n"
        "\t\t\tconsole-size = <0x80000>;\n\t\t\trecord-size = <0x8000>;\n"
        "\t\t\tpmsg-size = <0x8000>;\n\t\t\tecc-size = <16>;\n\t\t};\n\t};\n")
    dts.write_text(dts.read_text().replace("\tchosen {", node + "\tchosen {", 1))
    out = work / "virt-ramoops.dtb"
    subprocess.run(["dtc", "-f", "-q", "-I", "dts", "-O", "dtb", "-o", str(out), str(dts)],
                   check=True, stderr=subprocess.DEVNULL)
    return out


def run_cycle(img, dtb, token, log_path, timeout=150):
    """Boot with guest-reset enabled; the probe warm-resets once, then reports."""
    done = (PASS, FAIL)
    deadline = time.monotonic() + timeout
    transcript = b""
    with log_path.open("wb") as log, subprocess.Popen(
        ["qemu-system-arm", "-machine", "virt,highmem=off", "-cpu", "cortex-a15",
         "-smp", "2", "-m", "2G", "-nographic",
         "-kernel", str(img / "zImage"), "-dtb", str(dtb),
         "-initrd", str(img / "pstore-initramfs.cpio.gz"),
         "-append", f"console=ttyAMA0 rdinit=/init rainier.pstore={token}"],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True,
    ) as g:
        try:
            while not any(d in transcript for d in done):
                if time.monotonic() > deadline:
                    raise SystemExit(f"Timed out. See {log_path}")
                chunk = os.read(g.stdout.fileno(), 8192)
                if not chunk:
                    break
                log.write(chunk)
                transcript += chunk.replace(b"\r", b"")
        finally:
            g.terminate()
            try:
                g.wait(5)
            except subprocess.TimeoutExpired:
                g.kill()
    return transcript.decode(errors="replace")


def main():
    repo = Path(__file__).resolve().parents[2]
    img = repo / "artifacts/rainier-device"
    token = "PERSIST_" + secrets.token_hex(6)
    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        dtb = build_injected_dtb(work)
        t = run_cycle(img, dtb, token, img / "serial-pstore.log")
    boots = len(re.findall(r"Booting Linux", t))
    if "ramoops: using 0x100000@0xbf000000" not in t:
        raise SystemExit("FAIL: ramoops did not register at 0xbf000000")
    if boots < 2:
        raise SystemExit(f"FAIL: expected a warm reset (2 boots), saw {boots}")
    if "across warm reset: PASS" not in t or token not in t.split("PSTORE-TEST found", 1)[-1]:
        raise SystemExit("FAIL: marker was not recovered from the RAM console after reset")
    print(f"PASS: ramoops RAM console recovered the pre-reset marker {token} "
          f"after a warm reset ({boots} boots) — boot log captured without serial")


if __name__ == "__main__":
    main()
