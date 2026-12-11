"""Read model-level information from the stock BB10 USB discovery service."""

import argparse
from datetime import datetime, timezone
import http.client
import ipaddress
import json
import xml.etree.ElementTree as ET


DISCOVERY_PATH = "/cgi-bin/discovery.cgi"
MAX_RESPONSE_BYTES = 64 * 1024
PUBLIC_FIELDS = (
    "ModelName",
    "BoardConfig",
    "SystemMachine",
    "SystemVersion",
    "SystemRelease",
    "BootromVersion",
    "OsType",
    "PlatformVersion",
    "FlashSize",
    "ScreenWidth",
    "ScreenHeight",
    "DeveloperModeEnabled",
)


def usb_peer(host):
    interface = ipaddress.IPv4Interface(f"{host}/30")
    hosts = tuple(interface.network.hosts())
    if not interface.ip.is_link_local or interface.ip not in hosts:
        raise ValueError("Provide the host's usable link-local IPv4 address on the BB10 USB /30")
    return str(next(address for address in hosts if address != interface.ip))


def public_fields(body):
    if len(body) > MAX_RESPONSE_BYTES:
        raise ValueError("Discovery response exceeded the size limit")
    root = ET.fromstring(body)
    device = root.find("DeviceCharacteristics")
    if root.tag != "RimTabletResponse" or device is None:
        raise ValueError("Response has no BB10 device characteristics")

    fields = {name: device.findtext(name, "").strip() for name in PUBLIC_FIELDS}
    if fields["OsType"] != "BlackBerry 10" or not fields["ModelName"] or not fields["SystemMachine"]:
        raise ValueError("Response is missing the expected BB10 identity")
    return fields


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", help="Host IPv4 address on the BlackBerry USB /30 link")
    args = parser.parse_args()

    try:
        peer = usb_peer(args.host)
    except ValueError:
        parser.error("provide the host's usable link-local IPv4 address on the BB10 USB /30")

    connection = http.client.HTTPConnection(peer, timeout=4, source_address=(args.host, 0))
    try:
        connection.request("GET", DISCOVERY_PATH)
        response = connection.getresponse()
        if response.status != 200:
            parser.exit(1, f"BB10 discovery returned HTTP {response.status}\n")
        fields = public_fields(response.read(MAX_RESPONSE_BYTES + 1))
    except (OSError, http.client.HTTPException, ET.ParseError, ValueError):
        parser.exit(1, "Could not read a valid BB10 discovery response on the USB link\n")
    finally:
        connection.close()

    print(json.dumps({
        "collected_at_utc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "transport": "USB CDC NCM",
        "request": f"GET {DISCOVERY_PATH}",
        "http_status": response.status,
        "device_characteristics": fields,
    }, indent=2))


if __name__ == "__main__":
    main()
