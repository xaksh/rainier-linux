#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""q5-panel: stop and start the Q5's panel the way BB10 does. For tests on the phone.

  q5-panel.py check     read the registers this relies on, change nothing
  q5-panel.py start     reset the panel, send its start sequence, start the video
  q5-panel.py test      two rounds of stop and start, a big number after each
  q5-panel.py wait      the same, after the space bar is pressed (within 6 hours)

The panel is "Cascade", JDI version (BB10 lcdif: panelId=0x2812). Sequence, delays and
levels: cascade_panel_* in BB10's displayHAL-rainier.so, set_level and set_power in
bkltHAL-rainier.so (read from the disassembly). Never use it on another panel version.
"""
import fcntl, glob, mmap, os, select, struct, sys, time

LOG = "/root/q5-panel.log"
def log(*a):
    s = time.strftime("%T ") + " ".join(map(str, a))
    print(s, flush=True)
    with open(LOG, "a") as f:
        f.write(s + "\n"); f.flush(); os.fsync(f.fileno())

mem = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
def io(phys): return memoryview(mmap.mmap(mem, 4096, offset=phys)).cast("I")
DSI, TG, TLMM = io(0x04700000), io(0x051E0000), io(0x00801000)
CTRL = 0x30000137                       # as BB10 leaves it: video and command engine on
RST_CFG, RST_IO = 97 * 4, 97 * 4 + 1    # TLMM 97: panel reset, high = out of reset

FB = os.open("/dev/fb0", os.O_RDWR)
STRIDE = int(open("/sys/class/graphics/fb0/stride").read())
FBM = mmap.mmap(FB, STRIDE * 720)
FBP = struct.unpack_from("<16sL", fcntl.ioctl(FB, 0x4602, bytes(128)))[1]
CMD = STRIDE * 720 - 64                 # the last 16 pixels hold the packet while it is sent

class Lm3585:
    """Backlight and the panel's vpos/vneg supply, 0x31 on GSBI2."""
    def __init__(s):
        for b in glob.glob("/sys/bus/i2c/devices/i2c-*"):
            if "16180000.i2c" in os.path.realpath(b + "/device"):
                s.fd = os.open("/dev/" + os.path.basename(b), os.O_RDWR)
                fcntl.ioctl(s.fd, 0x0703, 0x31)
                return
        raise RuntimeError("no GSBI2 bus")
    def rd(s, r): os.write(s.fd, bytes([r])); return os.read(s.fd, 1)[0]
    def wr(s, r, v): os.write(s.fd, bytes([r, v]))
BL = Lm3585()

def ms(t): time.sleep(t / 1000)

# LM3585 enable register, bits 0..3 and 5 as bkltHAL switches them for the chip revision
# that has bit 3 (the Q5 reads 0x3f). Bit 4 lets the panel dim the light (CABC): after a
# panel reset its brightness is 0 and the picture stays unlit, so bit 4 is cleared.
# VERIFIED 2026-12-27: level 0 -> 1500 adds 49 mA with bit 4 clear, 0 mA with it set.
def supply_off():
    en = BL.rd(1); saved = {r: BL.rd(r) for r in (1, 2, 3, 8, 10)}
    if en & ~0x10 != 0x2f: raise RuntimeError("LM3585 enable is %#x, expected 0x2f or 0x3f" % en)
    for bit, wait in ((0x20, 1), (0x04, 1), (0x02, 100), (0x08, 1), (0x01, 1)):
        en &= ~bit; BL.wr(1, en); ms(wait)
    return saved

def supply_on(saved):
    for r, v in ((2, 0), (3, 0), (10, 0), (8, 10)): BL.wr(r, v)
    en = BL.rd(1)
    for bit, wait in ((0x01, 9), (0x08, 100), (0x02, 1), (0x04, 5)):
        en |= bit; BL.wr(1, en); ms(wait)       # 4.4 V
    BL.wr(10, 6); ms(1)                         # 5.0 V

def light_on(saved):
    for r in (2, 3, 8): BL.wr(r, saved[r])
    BL.wr(1, saved[1] & ~0x10)

def packet(dtype, data):
    if dtype == 0x05: b = struct.pack("<I", 1 << 31 | dtype << 16 | data[0])
    else: b = struct.pack("<I", 3 << 30 | dtype << 16 | len(data)) + bytes(data)
    b += b"\xff" * (-len(b) % 4)
    keep = FBM[CMD:CMD + 64]
    FBM[CMD:CMD + len(b)] = b; ms(.2)
    DSI[0x10c // 4] = DSI[0x10c // 4] & 0x02020202 | 1
    DSI[0x44 // 4] = FBP + CMD; DSI[0x48 // 4] = len(b); DSI[0x8c // 4] = 1
    for _ in range(200):
        if DSI[0x10c // 4] & 1: break
        ms(.5)
    else: log("packet %02Xh: not sent, STATUS %#x" % (data[0], DSI[1]))
    FBM[CMD:CMD + 64] = keep

def video_off():
    TG[0] = 0; ms(50)
    DSI[0] = CTRL & ~2; DSI[0x38 // 4] = 0x14000000; ms(5)      # command mode, low power
def video_on():
    DSI[0x38 // 4] = 0x10000000; DSI[0] = CTRL; ms(5); TG[0] = 1

def reset(v): TLMM[RST_IO] = 2 if v else 0

def stop(supply):
    packet(0x05, [0x28]); ms(80)
    packet(0x05, [0x10]); ms(80)
    video_off()
    saved = supply_off() if supply else None
    ms(100)
    packet(0x29, [0xb0, 0]); packet(0x29, [0xb1, 1]); reset(0)
    return saved

def start(saved):
    video_off()
    reset(0); ms(4); reset(1)
    if saved: supply_on(saved)
    ms(10)
    packet(0x29, [0xb0, 0x00])
    packet(0x29, [0xe4, 0, 0, 0, 0, 0x08])
    packet(0x29, [0xd0, 0x45, 0x45, 0x71]); ms(1)
    packet(0x05, [0x11]); ms(25)
    packet(0x29, [0xd0, 0x52, 0x4a])
    packet(0x29, [0xb9, 0x02, 0x00, 0x76, 0x00, 0xba, 0xbb, 0xbf, 0xcc, 0xe3, 0x46, 0x81, 0x31])
    packet(0x29, [0xbd, 0xff, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0x80, 0x20, 0x00, 0x00])
    packet(0x29, [0xbe, 0xff, 0x0f, 0x00, 0x18, 0x04, 0x04, 0x00, 0x5d])
    packet(0x29, [0xb0, 0x03]); ms(20)
    packet(0x05, [0x29])
    video_on(); ms(50)
    if saved: light_on(saved)
    else: BL.wr(1, BL.rd(1) & ~0x10)

def state():
    return "DSI %#x STATUS %#x TG %d RESET cfg %#x io %#x LM3585 01=%#x 02=%#x 03=%#x 08=%#x 0a=%#x" % (
        DSI[0], DSI[1], TG[0], TLMM[RST_CFG], TLMM[RST_IO], *(BL.rd(r) for r in (1, 2, 3, 8, 10)))

FONT = {1: "010110010010111", 2: "111001111100111", 3: "111001111001111"}
def number(n):
    white, dot = b"\xff\xff\xff\0", b"\x80\x20\0\0"
    for y in range(720):
        r = bytearray(white * 720)
        if 60 <= y < 660:
            for c in range(3):
                if FONT[n][(y - 60) // 120 * 3 + c] == "1":
                    r[(180 + c * 120) * 4:(300 + c * 120) * 4] = dot * 120
        FBM[y * STRIDE:y * STRIDE + 2880] = bytes(r)

P, BLANK = "/sys/module/rainier_fb/parameters/", "/sys/class/graphics/fb0/blank"
def put(p, v): open(p, "w").write(str(v))

def round_(n):
    """1: panel only. 2: also its supply. 3: also the DSI link."""
    number(n); log("round", n, "before:", state())
    saved = stop(n >= 2)
    log("round", n, "off:   ", state())
    if n == 3:
        old = open(P + "panel_sleep").read().strip()
        DSI[0x38 // 4] = 0x10000000; DSI[0] = CTRL; TG[0] = 1; ms(20)
        put(P + "panel_sleep", 0); put(P + "pocket_stop", 2)
        try: put(BLANK, 1); time.sleep(3); put(BLANK, 0)
        finally: put(P + "pocket_stop", 0); put(P + "panel_sleep", old)
    else: time.sleep(3)
    start(saved)
    log("round", n, "on:    ", state())
    time.sleep(6)

def space(t):
    fds = [os.open(p, os.O_RDONLY | os.O_NONBLOCK) for p in glob.glob("/dev/input/event*")]
    size, end = struct.calcsize("llHHi"), time.time() + t
    while time.time() < end:
        for f in select.select(fds, [], [], end - time.time())[0]:
            try: d = os.read(f, size * 64)
            except OSError: continue
            for i in range(0, len(d) - size + 1, size):
                if struct.unpack_from("llHHi", d, i)[2:] == (1, 57, 1): return True
    return False

def main():
    log(sys.argv[1:], state())
    a = sys.argv[1] if len(sys.argv) > 1 else "check"
    if a == "check": return
    if DSI[0] != CTRL or TLMM[RST_CFG] != 0x2c0 or BL.rd(1) & ~0x10 != 0x2f:
        sys.exit("not the expected state, nothing done")
    if a == "start": start(None)
    elif a == "test" or a == "wait" and space(6 * 3600):
        for n in (1, 2): round_(n)      # round 3 (link off) leaves the panel deaf at high speed
    log("done")

main()
