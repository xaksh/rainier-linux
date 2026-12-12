#!/usr/bin/env python3
# Read-only dump of SAW0/SAW1 status/PMIC regs via /dev/mem (MIT)
import mmap, os, struct, sys
BASES = {"saw0": 0x02089000, "saw1": 0x02099000}
OFFS = [0x0c, 0x14, 0x20, 0x24, 0x28, 0x2c, 0x30]
fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
for name, base in BASES.items():
    m = mmap.mmap(fd, 0x1000, mmap.MAP_SHARED, mmap.PROT_READ, offset=base)
    vals = []
    for o in OFFS:
        vals.append("+0x%02x=0x%08x" % (o, struct.unpack("<I", m[o:o+4])[0]))
    print(name, " ".join(vals))
    m.close()
os.close(fd)
