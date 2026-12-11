"""Boot the emulated Versatile Express board and exercise a serial login shell."""

import os
from pathlib import Path
import secrets
import selectors
import subprocess
import time


def main():
    repo = Path(__file__).resolve().parents[2]
    log_path = repo / "artifacts/qemu/serial.log"
    marker = secrets.token_hex(10).encode()
    command = (
        b"test -r /proc/cpuinfo && test -d /sys/class/tty && "
        b"test \"$(uname -m)\" = armv7l && /bin/busybox true && "
        b"printf '\\nRAINIER-%s\\n' " + marker + b"\n"
    )
    stages = [(b"login: ", b"root\n"), (b"# ", command), (b"\nRAINIER-" + marker + b"\n", None)]
    deadline = time.monotonic() + 120
    with log_path.open("wb") as log, subprocess.Popen(
        ["bash", str(repo / "scripts/qemu-arm.sh")],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    ) as guest:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(guest.stdout, selectors.EVENT_READ)
                tail = b""
                for expected, response in stages:
                    while expected not in tail:
                        remaining = deadline - time.monotonic()
                        if remaining <= 0 or not selector.select(remaining):
                            raise SystemExit(f"Timed out waiting for {expected!r}. See {log_path}")
                        chunk = os.read(guest.stdout.fileno(), 8192)
                        if not chunk:
                            raise SystemExit(f"QEMU exited before {expected!r}. See {log_path}")
                        log.write(chunk)
                        log.flush()
                        tail = (tail + chunk.replace(b"\r", b""))[-65536:]
                    tail = tail.partition(expected)[2]
                    if response:
                        guest.stdin.write(response)
                        guest.stdin.flush()
            print("PASS: ARMv7 BusyBox serial shell, procfs and sysfs")
        finally:
            guest.terminate()
            try:
                guest.wait(5)
            except subprocess.TimeoutExpired:
                guest.kill()


if __name__ == "__main__":
    main()
