"""Boot the Rainier kernel on the Krait-shaped QEMU machine and check its report.

The guest runs boot/probe/rainier-probe.c as PID 1. The test passes when the
kernel brings up both CPUs, sees about 2 GiB of RAM with highmem in use,
registers the MSM8960 drivers the R094 description needs, and echoes a fresh
marker. QEMU has no MSM8960 model, so those drivers register but never probe.
"""

import os
from pathlib import Path
import re
import secrets
import selectors
import subprocess
import time

TWO_GIB_KB = 2 * 1024 * 1024
EXPECTED_DRIVERS = ("msm_serial", "gsbi", "msm8960-pinctrl", "gcc-msm8960")


def boot(repo, log_path, marker, timeout=180):
    end = f"RAINIER-PROBE end {marker}\n".encode()
    deadline = time.monotonic() + timeout
    transcript = b""
    with log_path.open("wb") as log, subprocess.Popen(
        ["bash", str(repo / "scripts/qemu-rainier.sh"), f"rainier.marker={marker}"],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    ) as guest:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(guest.stdout, selectors.EVENT_READ)
                while end not in transcript:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        raise SystemExit(f"Timed out waiting for the probe report. See {log_path}")
                    chunk = os.read(guest.stdout.fileno(), 8192)
                    if not chunk:
                        raise SystemExit(f"QEMU exited before the probe report. See {log_path}")
                    log.write(chunk)
                    log.flush()
                    transcript += chunk.replace(b"\r", b"")
        finally:
            guest.terminate()
            try:
                guest.wait(5)
            except subprocess.TimeoutExpired:
                guest.kill()
    return transcript.decode(errors="replace")


def parse(transcript):
    report = {}
    for match in re.finditer(r"^RAINIER-PROBE (\S+?)=(.*)$", transcript, re.M):
        report[match.group(1)] = match.group(2).strip()
    return report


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
    for name in EXPECTED_DRIVERS:
        if report.get(f"driver.{name}") != "registered":
            failures.append(f"driver {name} is not registered")
    return failures


def main():
    repo = Path(__file__).resolve().parents[2]
    log_path = repo / "artifacts/rainier/serial.log"
    marker = secrets.token_hex(10)
    report = parse(boot(repo, log_path, marker))
    failures = check(report)
    if failures:
        raise SystemExit("FAIL: " + "; ".join(failures) + f". See {log_path}")
    print(
        "PASS: Rainier kernel {release} on 2x Cortex-A15, MemTotal {mem} kB "
        "(highmem {high} kB), MSM8960 drivers registered".format(
            release=report.get("machine", "").split("release=")[-1],
            mem=report["memtotal_kb"],
            high=report["hightotal_kb"],
        )
    )


if __name__ == "__main__":
    main()
