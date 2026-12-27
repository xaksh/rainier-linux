#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare BB10's running DSI video stream with one restarted by Linux (JDI panel, Q5).

Run once on a fresh start from BB10, while the picture is still good. Ends with a
restarted stream, so the screen is probably dark afterwards. Never reads register A1h
(panel serial). Needs q5-panel.py next to it. Writes /root/q5-stream-ref.txt.
"""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
sys.argv = ["x", "check"]
exec(open(here + "/q5-panel.py").read().replace("\nmain()\n", "\n"))
OUT = open("/root/q5-stream-ref.txt", "w")
def out(*a):
    s = " ".join(map(str, a)); print(s, flush=True); OUT.write(s + "\n"); OUT.flush(); os.fsync(OUT.fileno())

BLOCKS = [("DSI", 0x04700000, 0x000, 0x67c, (0x68, 0x6c, 0x70, 0x74)),
          ("TG", 0x051E0000, 0x000, 0x060, ()),
          ("DMAP", 0x05190000, 0x000, 0x020, ()),
          ("OVP0", 0x05110000, 0x000, 0x020, ()),
          ("RGB1", 0x05140000, 0x000, 0x064, ())]
# only clock registers that rainier_fb.c reads too
MMCC = (0x04c, 0x050, 0x054, 0x058, 0x05c, 0x090, 0x0b0, 0x0c0, 0x0c4, 0x0c8, 0x0cc, 0x0d0,
        0x11c, 0x130, 0x134, 0x138, 0x16c, 0x190, 0x208, 0x20c, 0x210, 0x1cc, 0x1d0, 0x1e8)
MAPS = {}
def snap():
    r = {}
    for name, base, a, b, skip in BLOCKS:
        m = MAPS.setdefault(base, io(base))
        for o in range(a, b, 4):
            if o not in skip: r["%s+%03x" % (name, o)] = m[o // 4]
    m = MAPS.setdefault(0x04000000, io(0x04000000))
    for o in MMCC: r["MMCC+%03x" % o] = m[o // 4]
    for g in (0, 1, 2, 3, 8, 10): r["LM3585+%02x" % g] = BL.rd(g)
    return r
def diff(w, a, b):
    out("==", w); n = 0
    for k in a:
        if a[k] != b[k]: out("  %s %08x -> %08x" % (k, a[k], b[k])); n += 1
    out("  %d of %d differ" % (n, len(a)))

def swreset(): DSI[0x114 // 4] = 1; ms(1); DSI[0x114 // 4] = 0; ms(1)
def tx(h):
    keep = FBM[CMD:CMD + 4]; FBM[CMD:CMD + 4] = struct.pack("<I", h); ms(1)
    DSI[0x10c // 4] = DSI[0x10c // 4] & 0x02020202 | 1
    DSI[0x44 // 4] = FBP + CMD; DSI[0x48 // 4] = 4; DSI[0x8c // 4] = 1
    for _ in range(60):
        if DSI[0x10c // 4] & 1: break
        ms(1)
    FBM[CMD:CMD + 4] = keep
def gen_read(reg, n):
    tx(1 << 31 | 0x37 << 16 | n); tx(1 << 31 | 1 << 29 | 0x14 << 16 | reg); ms(5)
    b = b"".join(struct.pack(">I", DSI[(0x68 + 4 * i) // 4]) for i in (3, 2, 1, 0)); swreset()
    return b.hex()
def be(v): return [0xbe, 0xff, v, 0, 0x18, 4, 4, 0, 0x5d]
def stop_and_read(w):
    TG[0] = 0; ms(60); DSI[0] = CTRL & ~2; DSI[0x38 // 4] = 0x14000000; ms(2); swreset()
    packet(0x29, [0xb0, 0])
    out(w, "BE", gen_read(0xbe, 8), "B5", gen_read(0xb5, 3), "B6", gen_read(0xb6, 2))
def restart():
    swreset(); DSI[0x38 // 4] = DMA; DSI[0] = CTRL; ms(5); TG[0] = 1; ms(300)

if DSI[0] != CTRL or not TG[0]: sys.exit("no running stream, nothing done")
ref = snap(); DMA = ref["DSI+038"]
out("DMA_CTRL of the working stream %08x" % DMA)
for k, v in ref.items(): OUT.write("%s %08x\n" % (k, v))
diff("working stream, 1 s later", ref, (ms(1000), snap())[1])
# A command inside BB10's stream, sent as the kernel sends its own.
packet(0x29, [0xb0, 0]); packet(0x29, be(5)); ms(60)
stop_and_read("sent in BB10's stream:   ")
packet(0x29, be(0x0f))
restart(); mine = snap(); diff("restarted stream against BB10's", ref, mine)
packet(0x29, [0xb0, 0]); packet(0x29, be(5)); ms(60)
stop_and_read("sent in restarted stream:")
packet(0x29, be(0x0f)); packet(0x29, [0xb0, 3]); restart()
out("done")
