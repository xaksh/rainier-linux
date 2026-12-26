#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract the rear camera sensor's (ST VB6955) patch from BB10's own driver.

    extract-vb6955-patch.py libOsprey_VB6955_5M_Bayer.so rainier-vb6955.bin

The library is on the phone under BB10.  Copy the output to /lib/firmware on
the Debian card; kernel/rainier_cam.c loads it.  It is ST's code: do not commit
or publish it.

Output: blocks of register (16 bit, big endian), length (same), data, in the
order the library writes them.
"""
import struct
import sys

# symbol in the library, sensor register it is written to
BLOCKS = (("Bank2", 0xF800), ("Bank3", 0x35D8), ("Bank4", 0x35F6))


def symbols(d):
    shoff, = struct.unpack_from("<I", d, 32)
    shentsize, shnum = struct.unpack_from("<HH", d, 46)
    secs = [struct.unpack_from("<10I", d, shoff + i * shentsize) for i in range(shnum)]
    for s in secs:
        if s[1] == 11:  # SHT_DYNSYM
            names = secs[s[6]][4]
            for o in range(s[4], s[4] + s[5], 16):
                n, value, size = struct.unpack_from("<III", d, o)
                end = d.index(b"\0", names + n)
                yield d[names + n:end].decode(), value, size


def at(d, addr, size):
    phoff, = struct.unpack_from("<I", d, 28)
    phnum, = struct.unpack_from("<H", d, 44)
    for i in range(phnum):
        t, off, va, _, filesz, _, _, _ = struct.unpack_from("<8I", d, phoff + 32 * i)
        if t == 1 and va <= addr and addr + size <= va + filesz:
            return d[off + addr - va:off + addr - va + size]
    raise SystemExit("address 0x%x is not in the file" % addr)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    d = open(sys.argv[1], "rb").read()
    if d[:5] != b"\x7fELF\x01":
        raise SystemExit("not a 32-bit ELF file")
    sym = {n: (v, s) for n, v, s in symbols(d)}
    out = b""
    for name, reg in BLOCKS:
        value, size = sym["OspreyVB6955_Register_" + name]
        out += struct.pack(">HH", reg, size) + at(d, value, size)
        print("%s: %d bytes to 0x%04x" % (name, size, reg))
    open(sys.argv[2], "wb").write(out)


main()
