"""Verify the ATAG list the launcher hands the zImage in r2.

CONFIG_ARM_ATAG_DTB_COMPAT folds this list into the appended R094 DTB, so its
layout must be exactly what the ARM decompressor's atags_to_fdt expects:
ATAG_CORE first, well-formed ATAG_MEM entries that agree with the DTB memory
node, an ATAG_CMDLINE, and an ATAG_NONE terminator. A malformed list is the
kind of bug that silently bricks a first boot, so it is checked here on the
host from the real atag_build.c.
"""

import struct
import subprocess
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / "boot/launcher/atag_build.c"

ATAG_CORE = 0x54410001
ATAG_MEM = 0x54410002
ATAG_CMDLINE = 0x54410009
ATAG_NONE = 0x00000000

EXPECT_BANKS = [(0x90000000, 0x2F100000), (0xC0000000, 0x40000000)]
EXPECT_CMDLINE = "earlycon root=/dev/ram0 rw rdinit=/init"


def build_blob():
    with tempfile.TemporaryDirectory() as td:
        exe = Path(td) / "atag_build"
        out = Path(td) / "atags.bin"
        subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(SRC), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(out)], check=True)
        return out.read_bytes()


def parse(blob):
    """Walk the ATAG list; return the ordered list of (tag, body_bytes)."""
    tags, pos = [], 0
    while pos + 8 <= len(blob):
        size, tag = struct.unpack_from("<II", blob, pos)
        if tag == ATAG_NONE:
            tags.append((tag, b""))
            break
        body = blob[pos + 8:pos + size * 4]
        tags.append((tag, body))
        pos += size * 4
    return tags


def main():
    tags = parse(build_blob())
    failures = []

    if not tags or tags[0][0] != ATAG_CORE:
        failures.append("list does not start with ATAG_CORE")
    if not tags or tags[-1][0] != ATAG_NONE:
        failures.append("list does not end with ATAG_NONE")

    mems = [struct.unpack("<II", body) for tag, body in tags if tag == ATAG_MEM]
    banks = [(start, size) for size, start in mems]
    if banks != EXPECT_BANKS:
        failures.append(f"ATAG_MEM banks {[(hex(s), hex(z)) for s, z in banks]} "
                        f"!= expected {[(hex(s), hex(z)) for s, z in EXPECT_BANKS]}")

    cmds = [body for tag, body in tags if tag == ATAG_CMDLINE]
    if len(cmds) != 1:
        failures.append(f"expected exactly one ATAG_CMDLINE, got {len(cmds)}")
    else:
        cmdline = cmds[0].split(b"\0", 1)[0].decode()
        if cmdline != EXPECT_CMDLINE:
            failures.append(f"cmdline {cmdline!r} != {EXPECT_CMDLINE!r}")

    if failures:
        raise SystemExit("FAIL: " + "; ".join(failures))
    print(f"PASS: ATAG list well-formed: CORE, {len(banks)} MEM banks matching "
          f"the DTB, cmdline {EXPECT_CMDLINE!r}, NONE terminator")


if __name__ == "__main__":
    main()
