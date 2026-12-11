"""Prove the AP-watchdog takeover hook uses mainline's cpu-offset addressing.

The R094 DT node timer@200a000 carries cpu-offset = <0x80000>; mainline
qcom-wdt.c adds it to the reg base before mapping ("We use CPU0's DGT for
the watchdog"), so the real AP watchdog registers are at 0x0208A000 with
the APCS layout (+0x38/+0x40/+0x44/+0x4C/+0x5C), and the raw 0x0200A000
window is a per-CPU alias that stalled the bus when probed on the handset
(E32, 2026-12-08).

This test boots the device-profile zImage on QEMU with a synthetically
extended virt DTB -- the real R094 node shape (reg 0x0200A000 + cpu-offset
0x80000) pointing into QEMU's unmapped address space -- and requires the
takeover hook to log the offset-adjusted effective base 0x0208A000, read
EN/STS/BARK/BITE through the APCS offsets without faulting, disable the
(fake) watchdog, and let the kernel reach the probe's end marker.

What this proves offline: find node -> read cpu-offset -> apply it -> map
the effective base -> APCS register offsets -> read/write/log, end to end.
The register contents are fake on QEMU (reads of the unmapped effective
base return 0 without faulting); the live handset's first boot (the
EN/STS entry state the hook prints there) remains the final proof.

The early-boot "Can't get irq" / "Failed to initialize ... -22" lines for
the synthetic node are harmless noise: the node carries no interrupts
property, and the hook needs neither an irq nor a clock. The built-in
qcom_wdt driver also fails to bind ("failed to get input clock"), which is
exactly why this kernel needs the takeover hook.

Run: python3 boot/tests/qemu_rainier_wdt_node.py  (needs artifacts/rainier-device)
"""

import os
import re
import secrets
import selectors
import subprocess
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
IMG = REPO / "artifacts/rainier-device"
LOG = IMG / "serial-wdt-node.log"

SYNTHETIC_NODE = """
\t{name} {{
\t\tcompatible = "qcom,kpss-wdt-msm8960", "qcom,kpss-timer", "qcom,msm-timer";
\t\treg = {reg};
\t\tcpu-offset = <0x80000>;
\t}};
"""


def _run(cmd, **kw):
    return subprocess.run(cmd, check=True, **kw)


def synthetic_dtb(work):
    """QEMU's virt DTB plus the R094 watchdog node shape, at the root."""
    virt = work / "virt.dtb"
    # dumpdtb needs -kernel and -net none on this QEMU build: a kernel-less
    # run dies on the missing efi-virtio.rom before writing anything (same
    # workaround as the appended-DTB test). QEMU writes the DTB and exits.
    _run(["qemu-system-arm", "-machine", f"virt,highmem=off,dumpdtb={virt}",
          "-cpu", "cortex-a15", "-smp", "2", "-m", "2G", "-nographic",
          "-kernel", str(IMG / "zImage"), "-net", "none"],
         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    dts = work / "virt.dts"
    _run(["dtc", "-I", "dtb", "-O", "dts", "-o", str(dts), str(virt)],
         stderr=subprocess.DEVNULL)
    text = dts.read_text()
    m = re.search(r"#address-cells\s*=\s*<(0x0[12])>;", text)
    cells = int(m.group(1), 16) if m else 1
    reg = ("<0x0200a000 0x100>" if cells == 1
           else "<0x00 0x0200a000 0x00 0x100>")
    idx = text.rfind("};")
    text = text[:idx] + SYNTHETIC_NODE.format(name="rainier-wdt-alias", reg=reg) + text[idx:]
    dts.write_text(text)
    out = work / "synthetic.dtb"
    _run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(out), str(dts)],
         stderr=subprocess.DEVNULL)
    return out


def main():
    if not (IMG / "zImage").exists():
        raise SystemExit("run scripts/build-rainier-kernel.sh device first")
    marker = secrets.token_hex(10)
    end = f"RAINIER-PROBE end {marker}\n".encode()
    deadline = time.monotonic() + 180
    transcript = b""

    with tempfile.TemporaryDirectory() as td:
        dtb = synthetic_dtb(Path(td))
        with LOG.open("wb") as log, subprocess.Popen(
            ["qemu-system-arm", "-machine", "virt,highmem=off", "-cpu", "cortex-a15",
             "-smp", "2", "-m", "2G", "-nographic",
             "-kernel", str(IMG / "zImage"), "-dtb", str(dtb),
             "-initrd", str(IMG / "probe-initramfs.cpio.gz"),
             "-append", f"console=ttyAMA0 rdinit=/init panic=-1 rainier.marker={marker}",
             "-display", "none", "-monitor", "none", "-serial", "stdio",
             "-net", "none", "-no-reboot"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, start_new_session=True,
        ) as g:
            try:
                with selectors.DefaultSelector() as sel:
                    sel.register(g.stdout, selectors.EVENT_READ)
                    while end not in transcript:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0 or not sel.select(remaining):
                            raise SystemExit(f"Timed out. See {LOG}")
                        chunk = os.read(g.stdout.fileno(), 8192)
                        if not chunk:
                            break
                        transcript += chunk.replace(b"\r", b"")
                log.write(transcript)
            finally:
                g.terminate()
                try:
                    g.wait(5)
                except subprocess.TimeoutExpired:
                    g.kill()

    text = transcript.decode(errors="replace")
    failures = []
    # %pa prints phys_addr_t zero-padded on this kernel; tolerate leading zeros.
    if not re.search(r"raw base 0x0*200a000, cpu-offset 0x80000", text):
        failures.append("hook did not log the raw base + cpu-offset")
    if not re.search(r"AP watchdog at 0x0*208a000:", text):
        failures.append("hook did not log the offset-adjusted effective base 0x208a000")
    if "BARK=0x" not in text or "BITE=0x" not in text:
        failures.append("hook did not read BARK/BITE through the APCS offsets")
    if "AP watchdog disabled for bring-up" not in text:
        failures.append("hook did not complete the disable path")
    if f"RAINIER-PROBE end {marker}" not in text:
        failures.append("kernel did not reach the probe end marker after the hook ran")

    if failures:
        raise SystemExit("FAIL: " + "; ".join(failures))
    print("PASS: takeover hook applied cpu-offset 0x80000 (0x0200a000 -> "
          "0x0208a000), read/wrote the APCS-layout registers, and the kernel "
          "booted past it to the probe end marker")


if __name__ == "__main__":
    main()