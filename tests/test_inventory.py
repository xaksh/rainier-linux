import hashlib
import importlib.util
import json
import os
import tempfile
import unittest
from pathlib import Path


def load_tool(name, relative):
    path = Path(__file__).resolve().parents[1] / "tools" / relative
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


usb = load_tool("probe", "hardware-probe/probe_host.py")
bb10 = load_tool("bb10", "hardware-probe/probe_bb10.py")
firmware = load_tool("inventory", "firmware-inventory/inventory.py")


class TestBB10Discovery(unittest.TestCase):
    def test_selects_public_fields_only(self):
        fields = bb10.public_fields(b"""
            <RimTabletResponse><DeviceCharacteristics>
                <ModelName>Synthetic model</ModelName>
                <SystemMachine>Synthetic board</SystemMachine>
                <OsType>BlackBerry 10</OsType>
                <BbPin>private-pin</BbPin><IMEI>private-imei</IMEI>
                <Guid>private-guid</Guid><ECID>private-ecid</ECID>
            </DeviceCharacteristics></RimTabletResponse>
        """)
        self.assertEqual(fields["SystemMachine"], "Synthetic board")
        self.assertEqual(set(fields), set(bb10.PUBLIC_FIELDS))
        self.assertNotIn("private-", json.dumps(fields))

    def test_only_uses_the_other_host_on_the_link_local_network(self):
        self.assertEqual(bb10.usb_peer("169.254.12.10"), "169.254.12.9")
        for host in ("169.254.12.8", "169.254.12.11", "192.0.2.10"):
            with self.subTest(host=host), self.assertRaises(ValueError):
                bb10.usb_peer(host)


class TestHostProbe(unittest.TestCase):
    @unittest.skipIf(os.name == "nt", "Linux sysfs interface names contain colons")
    def test_sysfs_selects_vendor_and_excludes_serial(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name, vendor in [("1-1", "1234"), ("1-2", "0fca")]:
                device = root / name
                device.mkdir()
                for attr, value in {"idVendor": vendor, "idProduct": "8017", "serial": "private-fixture"}.items():
                    (device / attr).write_text(value)
            interface = root / "1-2" / "1-2:1.0"
            interface.mkdir()
            (interface / "bInterfaceNumber").write_text("00")
            (interface / "bInterfaceClass").write_text("02")
            rows = usb.linux_usb(root)
        self.assertEqual([row["interface"] for row in rows], [None, "00"])
        self.assertTrue(all(row["vendor"] == "0fca" for row in rows))
        self.assertNotIn("private-fixture", json.dumps(rows))

    def test_no_device(self):
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(usb.linux_usb(Path(folder)), [])


class TestFirmwareInventory(unittest.TestCase):
    def test_hash_and_identify_nested_synthetic_elf(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            subdir = root / "samples"
            subdir.mkdir()
            blob = bytearray(1024 * 1024 + 65)
            blob[:6] = b"\x7fELF\x01\x01"
            blob[18:20] = (40).to_bytes(2, "little")
            (subdir / "sample").write_bytes(blob)
            rows = list(firmware.inventory(root))
        self.assertEqual(rows, [{"path": "samples/sample", "sha256": hashlib.sha256(blob).hexdigest(),
                                 "bytes": len(blob), "format": "ELF", "e_machine": 40, "bits": 32}])

    def test_invalid_elf_header_remains_unidentified(self):
        self.assertEqual(firmware.classify(b"\x7fELF"), {"format": "unidentified"})

    def test_skips_symbolic_links(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            sample = root / "evidence"
            sample.mkdir()
            (root / "outside").write_bytes(b"private fixture")
            try:
                (sample / "linked").symlink_to(root / "outside")
            except OSError as error:
                self.skipTest(str(error))
            self.assertEqual(list(firmware.inventory(sample)), [])
