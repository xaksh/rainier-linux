"""Check the R094 reference device tree against the decoded stock records.

The source checks always run. The DTB checks run once
scripts/build-rainier-kernel.sh has compiled artifacts/rainier/*.dtb.
"""

from pathlib import Path
import re
import struct
import unittest

REPO = Path(__file__).resolve().parents[1]
DTS = REPO / "kernel/qcom-msm8960-rainier-r094.dts"
DTB = REPO / "artifacts/rainier/qcom-msm8960-rainier-r094.dtb"

# Decoded from proc/boot/ifs_variables.sh in BB10 10.3.2.2639 (r094-ifs.md).
STOCK_GSBI_UART = 0x1A140000
STOCK_USB_ID_UART = 0x1A040000
GSBI_PROT_I2C_UART = 6
GIC_SPI = 0
IRQ_TYPE_LEVEL_HIGH = 4


def parse_fdt(blob):
    """Return {path: {property: bytes}} for a flattened device tree."""
    magic, _, off_struct, off_strings = struct.unpack_from(">IIII", blob, 0)
    if magic != 0xD00DFEED:
        raise ValueError("not a DTB")

    def string_at(offset):
        end = blob.index(b"\0", off_strings + offset)
        return blob[off_strings + offset:end].decode()

    nodes, stack, pos = {}, [], off_struct
    while True:
        (token,) = struct.unpack_from(">I", blob, pos)
        pos += 4
        if token == 1:  # FDT_BEGIN_NODE
            end = blob.index(b"\0", pos)
            name = blob[pos:end].decode()
            pos = (end + 4) & ~3
            stack.append(name)
            nodes["/" + "/".join(n for n in stack if n)] = {}
        elif token == 2:  # FDT_END_NODE
            stack.pop()
        elif token == 3:  # FDT_PROP
            length, nameoff = struct.unpack_from(">II", blob, pos)
            pos += 8
            path = "/" + "/".join(n for n in stack if n)
            nodes[path][string_at(nameoff)] = blob[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif token == 4:  # FDT_NOP
            continue
        elif token == 9:  # FDT_END
            return nodes
        else:
            raise ValueError(f"bad token {token:#x}")


def cells(value):
    return list(struct.unpack(f">{len(value) // 4}I", value))


def text(value):
    return value.rstrip(b"\0").decode()


class R094SourceTest(unittest.TestCase):
    def setUp(self):
        self.source = DTS.read_text()

    def test_no_controller_is_enabled(self):
        self.assertNotRegex(self.source, r'status\s*=\s*"okay"')

    def test_memory_banks_from_live_map(self):
        # The reference placeholder is removed and replaced by the two
        # usable RAM banks read live from the R094 system page (2026-12-08).
        self.assertIn("/delete-node/ memory@80000000;", self.source)
        self.assertRegex(self.source, r"memory@90000000\s*{")

    def test_console_matches_stock_route(self):
        self.assertIn(f"serial@{STOCK_GSBI_UART:x}", self.source)
        self.assertRegex(self.source, r"serial0\s*=\s*&gsbi9_serial;")
        self.assertRegex(self.source, r"serial1\s*=\s*&gsbi8_serial;")


@unittest.skipUnless(DTB.exists(), "run scripts/build-rainier-kernel.sh first")
class R094BlobTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.nodes = parse_fdt(DTB.read_bytes())

    def test_gsbi9_uart(self):
        gsbi = self.nodes["/soc/gsbi@1a100000"]
        uart = self.nodes[f"/soc/gsbi@1a100000/serial@{STOCK_GSBI_UART:x}"]
        self.assertEqual(cells(gsbi["qcom,mode"]), [GSBI_PROT_I2C_UART])
        self.assertEqual(cells(uart["reg"]), [STOCK_GSBI_UART, 0x1000, 0x1A100000, 0x1000])
        self.assertEqual(cells(uart["interrupts"]), [GIC_SPI, 189, IRQ_TYPE_LEVEL_HIGH])
        self.assertEqual(text(gsbi["status"]), "disabled")
        self.assertEqual(text(uart["status"]), "disabled")
        self.assertNotIn("pinctrl-0", uart)

    def test_console_aliases(self):
        aliases = self.nodes["/aliases"]
        self.assertEqual(text(aliases["serial0"]), f"/soc/gsbi@1a100000/serial@{STOCK_GSBI_UART:x}")
        self.assertEqual(text(aliases["serial1"]), f"/soc/gsbi@1a000000/serial@{STOCK_USB_ID_UART:x}")
        self.assertEqual(text(self.nodes["/chosen"]["stdout-path"]), "serial0:115200n8")

    def test_candidate_pins_are_unreferenced(self):
        state = next(p for p in self.nodes if p.endswith("/gsbi9-uart-candidate-state"))
        self.assertEqual(self.nodes[state]["pins"], b"gpio93\0gpio94\0")
        phandle = self.nodes[state].get("phandle")
        for props in self.nodes.values():
            for name, value in props.items():
                if name.startswith("pinctrl-") and phandle and phandle in [value[i:i + 4] for i in range(0, len(value), 4)]:
                    self.fail(f"candidate pin state referenced by {name}")

    def test_memory_banks_and_storage_off(self):
        # Two banks confirmed as usable sysram on the live R094 map:
        # 753 MiB @ 0x90000000 and 1024 MiB @ 0xC0000000 (bb2droid Q20 choice).
        mem = self.nodes["/memory@90000000"]
        self.assertEqual(text(mem["device_type"]), "memory")
        self.assertEqual(cells(mem["reg"]), [0x90000000, 0x2F100000, 0xC0000000, 0x40000000])
        for path, props in self.nodes.items():
            if re.search(r"/(sdcc|mmc)@", path):
                self.assertEqual(text(props.get("status", b"okay")), "disabled", path)

    def test_every_enabled_node_is_inherited_soc_infrastructure(self):
        enabled = {p for p, props in self.nodes.items() if "status" in props and text(props["status"]) in ("okay", "ok")}
        self.assertFalse({p for p in enabled if "gsbi" in p or "serial" in p}, enabled)

    def test_ap_watchdog_node_present_for_takeover(self):
        # The RAINIER_WDT_TAKEOVER early hook (kernel/rainier_wdt.c,
        # docs/rainier-watchdog-takeover.md) disables the AP watchdog on
        # hand-off by searching DT for "qcom,kpss-wdt-msm8960". Mainline
        # qcom-wdt.c adds the node's cpu-offset ("We use CPU0's DGT for the
        # watchdog") to the reg base before mapping, so the real AP watchdog
        # registers are at 0x0208A000 with the APCS layout (+0x38/+0x40/
        # +0x44/+0x4C/+0x5C); the raw 0x0200A000 window is a per-CPU alias
        # that stalled the bus when probed on the handset (E32). Pin the
        # node, its raw base, the second compatible that selects the APCS
        # layout in mainline, and the offset the hook must apply.
        wdt = self.nodes["/soc/timer@200a000"]
        self.assertIn(b"qcom,kpss-wdt-msm8960", wdt["compatible"])
        self.assertIn(b"qcom,kpss-timer", wdt["compatible"])
        self.assertEqual(cells(wdt["reg"])[0], 0x200A000)
        self.assertEqual(cells(wdt["cpu-offset"])[0], 0x80000)


if __name__ == "__main__":
    unittest.main()
