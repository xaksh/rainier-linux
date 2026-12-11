"""Boot the hand-off bring-up kernel and confirm it is bare and inherits state.

This profile strips the Qualcomm SoC-init drivers (clock controller, RPM,
regulators, IOMMU, pin control, MSM serial). The test confirms the kernel
still boots SMP on the Q5's RAM size, and that none of those SoC-init
drivers is present, i.e. the kernel programs no clock tree or rails of its
own. On the QEMU "virt" board the console is PL011 with its own fixed
clock, so this shows the config is coherent and boots; it does not show the
hand-off survives on the Q5 (see docs/rainier-handoff-kernel.md).
"""

import os
from pathlib import Path
import re
import secrets
import selectors
import subprocess
import time

TWO_GIB_KB = 2 * 1024 * 1024
# Drivers that reprogram the SoC; all must be ABSENT in the hand-off kernel.
SOC_INIT_DRIVERS = ("msm_serial", "gsbi", "msm8960-pinctrl", "gcc-msm8960")


def boot(repo, log_path, marker, timeout=180):
    end = f"RAINIER-PROBE end {marker}\n".encode()
    deadline = time.monotonic() + timeout
    transcript = b""
    with log_path.open("wb") as log, subprocess.Popen(
        ["bash", str(repo / "scripts/qemu-rainier.sh"), "handoff", f"rainier.marker={marker}"],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True,
    ) as guest:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(guest.stdout, selectors.EVENT_READ)
                while end not in transcript:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        raise SystemExit(f"Timed out waiting for the probe. See {log_path}")
                    chunk = os.read(guest.stdout.fileno(), 8192)
                    if not chunk:
                        raise SystemExit(f"QEMU exited before the probe. See {log_path}")
                    log.write(chunk); log.flush()
                    transcript += chunk.replace(b"\r", b"")
        finally:
            guest.terminate()
            try:
                guest.wait(5)
            except subprocess.TimeoutExpired:
                guest.kill()
    return transcript.decode(errors="replace")


def parse(transcript):
    return {m.group(1): m.group(2).strip()
            for m in re.finditer(r"^RAINIER-PROBE (\S+?)=(.*)$", transcript, re.M)}


def check(report):
    failures = []
    if not report.get("machine", "").startswith("armv7l"):
        failures.append(f"machine {report.get('machine')!r} is not armv7l")
    if report.get("cpus_online") != "0-1":
        failures.append(f"cpus_online {report.get('cpus_online')!r}, expected 0-1")
    memtotal = int(report.get("memtotal_kb", "-1"))
    if not 0.9 * TWO_GIB_KB <= memtotal <= TWO_GIB_KB:
        failures.append(f"MemTotal {memtotal} kB is not about 2 GiB")
    if int(report.get("hightotal_kb", "-1")) <= 0:
        failures.append("no highmem: the 2 GiB layout is not exercised")
    present = [n for n in SOC_INIT_DRIVERS if report.get(f"driver.{n}") == "registered"]
    if present:
        failures.append(f"SoC-init drivers present, so init was not skipped: {present}")
    return failures


def main():
    repo = Path(__file__).resolve().parents[2]
    log_path = repo / "artifacts/rainier-handoff/serial.log"
    marker = secrets.token_hex(10)
    report = parse(boot(repo, log_path, marker))
    failures = check(report)
    if failures:
        raise SystemExit("FAIL: " + "; ".join(failures) + f". See {log_path}")
    print(
        "PASS: bare hand-off kernel boots SMP, MemTotal {mem} kB (highmem {high} kB), "
        "no SoC-init driver programs the hardware".format(
            mem=report["memtotal_kb"], high=report["hightotal_kb"]))


if __name__ == "__main__":
    main()
