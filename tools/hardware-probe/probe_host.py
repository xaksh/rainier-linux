"""Report BlackBerry USB entries using host-maintained metadata only."""
import json
import platform
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path


def field(path):
    try:
        return path.read_text(encoding="ascii").strip().lower()
    except FileNotFoundError:
        return None


def linux_usb(root):
    entries = []
    for device in sorted(root.iterdir()):
        if field(device / "idVendor") != "0fca":
            continue
        product = field(device / "idProduct")
        if not product or not re.fullmatch(r"[0-9a-f]{4}", product):
            continue
        common = {"vendor": "0fca", "product": product}
        entries.append({**common, "interface": None, "class": field(device / "bDeviceClass")})
        for interface in sorted(device.glob(device.name + ":*")):
            number = field(interface / "bInterfaceNumber")
            if number is not None:
                entries.append({**common, "interface": number, "class": field(interface / "bInterfaceClass")})
    return entries


def main():
    if platform.system() == "Windows":
        script = Path(__file__).with_name("probe-windows.ps1")
        return subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-File", str(script)]).returncode
    if platform.system() != "Linux":
        sys.exit("Use Windows PnP or a Linux host with sysfs.")
    try:
        entries = linux_usb(Path("/sys/bus/usb/devices"))
    except FileNotFoundError:
        entries = None
    result = {
        "schema": 1,
        "source": "Linux USB sysfs",
        "captured_utc": datetime.now(timezone.utc).isoformat(),
        "entries": entries,
    }
    if entries is None:
        result["detail"] = "USB sysfs is unavailable. For a Windows-attached phone, run probe-windows.ps1 on Windows."
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
