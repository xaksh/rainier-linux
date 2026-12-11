"""Validate the first-boot boot bridge: appended DTB + inherit-state kernel.

The bb2droid-style launcher enters a raw zImage with its own r0/r1/r2 and no
DTB loader (see docs/rainier-handoff-kernel.md). The device kernel is built
with CONFIG_ARM_APPENDED_DTB, so the self-decompressor must use the R094 DTB
concatenated onto the zImage and NOT any DTB the bootloader left in r2.

This test proves three things against the real device-profile build in
artifacts/rainier-device:

  A. Shipping image structure. zImage-dtb = (zImage padded to 4 bytes) + the
     first-boot DTB, with the FDT magic exactly at the pad boundary and the
     appended FDT's total size equal to the standalone boot DTB.

  B. Appended DTB wins over r2. We append a *marked* copy of QEMU's own virt
     DTB (distinct /model and /chosen/bootargs) to the zImage and boot it
     while passing a different -append string (which QEMU writes into the r2
     DTB it generates). If the kernel reports the marked model and the marked
     command line, the appended DTB beat the bootloader's r2 DTB -- exactly
     the precedence the launcher relies on. (QEMU "virt" cannot pass ATAGs, so
     the ATAG->FDT merge path is exercised on the device, not here; the ATAG
     list the launcher emits is checked by boot/tests/test_atag_list.py.)

  C. The device kernel still boots to PID 1 SMP on the Q5's 2 GiB and remains
     inherit-state: msm_serial is linked (for the earlycon) but the SoC-init
     drivers (gsbi, pinctrl, clock controller) do not bind.
"""

import os
from pathlib import Path
import re
import secrets
import selectors
import subprocess
import tempfile
import time

TWO_GIB_KB = 2 * 1024 * 1024
FDT_MAGIC = b"\xd0\x0d\xfe\xed"
ZIMAGE_MAGIC = b"\x18\x28\x6f\x01"  # at offset 0x24
MARK_MODEL = "RAINIER-APPENDED-VIRT"
MARK_CMDLINE = "earlycon APPENDED_DTB_OK"


def _run(cmd, **kw):
    return subprocess.run(cmd, check=True, **kw)


def check_structure(img):
    failures = []
    zimg = (img / "zImage").read_bytes()
    blob = (img / "zImage-dtb").read_bytes()
    dtb = (img / "qcom-msm8960-rainier-r094-boot.dtb").read_bytes()
    if blob[0x24:0x28] != ZIMAGE_MAGIC:
        failures.append("zImage-dtb does not start with a zImage")
    pad = (len(zimg) + 3) & ~3
    if blob[pad:pad + 4] != FDT_MAGIC:
        failures.append(f"no FDT magic at the 4-byte pad boundary {pad}")
    appended_size = int.from_bytes(blob[pad + 4:pad + 8], "big")
    if appended_size != len(dtb):
        failures.append(f"appended DTB size {appended_size} != boot DTB {len(dtb)}")
    if blob[pad:] != dtb:
        failures.append("appended bytes are not the first-boot DTB verbatim")
    return failures


def _drain(proc, log, end, deadline):
    transcript = b""
    with selectors.DefaultSelector() as sel:
        sel.register(proc.stdout, selectors.EVENT_READ)
        while end not in transcript:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not sel.select(remaining):
                raise SystemExit(f"Timed out. See {log}")
            chunk = os.read(proc.stdout.fileno(), 8192)
            if not chunk:
                break
            transcript += chunk.replace(b"\r", b"")
    return transcript


def boot_appended(img, work, log_path, timeout=90):
    """Part B: boot zImage + a marked virt DTB; return the transcript."""
    virt = work / "virt.dtb"
    # This QEMU build (Ubuntu 8.2.2+ds) ships no efi-virtio.rom, and a
    # kernel-less dumpdtb run dies on that romfile lookup before writing
    # anything; -net none keeps the default netdev's boot-ROM lookup from
    # triggering it. With -kernel, QEMU writes the DTB and exits without
    # booting (the kernel never runs here).
    _run(["qemu-system-arm", "-machine", f"virt,highmem=off,dumpdtb={virt}",
          "-cpu", "cortex-a15", "-smp", "2", "-m", "2G", "-nographic",
          "-kernel", str(img / "zImage"), "-net", "none"],
         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    dts = work / "virt.dts"
    _run(["dtc", "-I", "dtb", "-O", "dts", "-o", str(dts), str(virt)],
         stderr=subprocess.DEVNULL)
    text = dts.read_text()
    text = text.replace('model = "linux,dummy-virt";', f'model = "{MARK_MODEL}";')
    text = re.sub(r'(stdout-path = "[^"]*";)',
                  r'\1\n\t\tbootargs = "' + MARK_CMDLINE + ' rdinit=/init";',
                  text, count=1)
    dts.write_text(text)
    marked = work / "virt-marked.dtb"
    _run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(marked), str(dts)],
         stderr=subprocess.DEVNULL)
    zimg = (img / "zImage").read_bytes()
    pad = (len(zimg) + 3) & ~3
    blob = work / "zImage-virtdtb"
    blob.write_bytes(zimg.ljust(pad, b"\0") + marked.read_bytes())

    end = b"APPENDED_DTB_OK"
    deadline = time.monotonic() + timeout
    with log_path.open("wb") as log, subprocess.Popen(
        ["qemu-system-arm", "-machine", "virt,highmem=off", "-cpu", "cortex-a15",
         "-smp", "2", "-m", "2G", "-nographic", "-kernel", str(blob),
         "-append", "FROM_QEMU_R2_THIS_SHOULD_BE_IGNORED", "-net", "none"],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True,
    ) as g:
        try:
            transcript = _drain(g, log_path, end, deadline)
            log.write(transcript)
        finally:
            g.terminate()
            try:
                g.wait(5)
            except subprocess.TimeoutExpired:
                g.kill()
    return transcript.decode(errors="replace")


def boot_probe(repo, log_path, marker, timeout=180):
    """Part C: boot the device kernel to the probe via the shared harness."""
    end = f"RAINIER-PROBE end {marker}\n".encode()
    deadline = time.monotonic() + timeout
    with log_path.open("wb") as log, subprocess.Popen(
        ["bash", str(repo / "scripts/qemu-rainier.sh"), "device", f"rainier.marker={marker}"],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True,
    ) as g:
        try:
            transcript = _drain(g, log_path, end, deadline)
            log.write(transcript)
        finally:
            g.terminate()
            try:
                g.wait(5)
            except subprocess.TimeoutExpired:
                g.kill()
    return transcript.decode(errors="replace")


def parse_probe(transcript):
    return {m.group(1): m.group(2).strip()
            for m in re.finditer(r"^RAINIER-PROBE (\S+?)=(.*)$", transcript, re.M)}


def main():
    repo = Path(__file__).resolve().parents[2]
    img = repo / "artifacts/rainier-device"
    failures = []

    failures += [f"[structure] {m}" for m in check_structure(img)]

    with tempfile.TemporaryDirectory() as td:
        work = Path(td)
        t = boot_appended(img, work, img / "serial-appended.log")
        if f"Machine model: {MARK_MODEL}" not in t:
            failures.append("[precedence] kernel did not use the appended DTB model")
        if f"Kernel command line: {MARK_CMDLINE}" not in t:
            failures.append("[precedence] appended DTB bootargs did not win over r2")
        if "THIS_SHOULD_BE_IGNORED" in t.split("Kernel command line:", 1)[-1][:120]:
            failures.append("[precedence] the bootloader r2 command line leaked in")

    marker = secrets.token_hex(10)
    report = parse_probe(boot_probe(repo, img / "serial-device.log", marker))
    if not report.get("machine", "").startswith("armv7l"):
        failures.append(f"[probe] machine {report.get('machine')!r} is not armv7l")
    if report.get("cpus_online") != "0-1":
        failures.append(f"[probe] cpus_online {report.get('cpus_online')!r}, expected 0-1")
    mem = int(report.get("memtotal_kb", "-1"))
    if not 0.9 * TWO_GIB_KB <= mem <= TWO_GIB_KB:
        failures.append(f"[probe] MemTotal {mem} kB is not about 2 GiB")
    if int(report.get("hightotal_kb", "-1")) <= 0:
        failures.append("[probe] no highmem")
    for soc in ("gsbi", "msm8960-pinctrl", "gcc-msm8960"):
        if report.get(f"driver.{soc}") == "registered":
            failures.append(f"[probe] {soc} bound: kernel is reprogramming the SoC")

    if failures:
        raise SystemExit("FAIL: " + "; ".join(failures))
    print("PASS: appended-DTB boot bridge works (appended DTB beats r2 DTB), "
          f"shipping image structure valid, device kernel boots to PID 1 "
          f"(MemTotal {report['memtotal_kb']} kB) and stays inherit-state")


if __name__ == "__main__":
    main()
