#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""2D drawing speed of the running X server (DISPLAY), through libX11/cairo."""
import ctypes as C, os, sys, time
X = C.CDLL("libX11.so.6"); vp, i, u, ul = C.c_void_p, C.c_int, C.c_uint, C.c_ulong
def fn(lib, n, r, *a):
    x = getattr(lib, n); x.restype = r; x.argtypes = a; return x
d = fn(X, "XOpenDisplay", vp, C.c_char_p)(None); assert d, "no display"
root = fn(X, "XDefaultRootWindow", ul, vp)(d)
class Attr(C.Structure): _fields_ = [("pad", C.c_ulong * 32)]
S = 700
win = fn(X, "XCreateSimpleWindow", ul, vp, ul, i, i, u, u, u, ul, ul)(d, root, 0, 0, S, S, 0, 0, 0)
oa = C.create_string_buffer(256); C.cast(C.addressof(oa) + 11 * 4, C.POINTER(i))[0] = 1   # override_redirect: no window manager
fn(X, "XChangeWindowAttributes", i, vp, ul, ul, vp)(d, win, 1 << 9, oa); fn(X, "XMapRaised", i, vp, ul)(d, win); sync = fn(X, "XSync", i, vp, i); sync(d, 0); time.sleep(1.5)
gc = fn(X, "XCreateGC", vp, vp, ul, ul, vp)(d, win, 0, None)
fg = fn(X, "XSetForeground", i, vp, vp, ul); rect = fn(X, "XFillRectangle", i, vp, ul, vp, i, i, u, u)
copy = fn(X, "XCopyArea", i, vp, ul, ul, vp, i, i, u, u, i, i)
vis = fn(X, "XDefaultVisual", vp, vp, i)(d, 0); cmap = fn(X, "XDefaultColormap", ul, vp, i)(d, 0)
buf = C.create_string_buffer(os.urandom(S * 4) * S)
img = fn(X, "XCreateImage", vp, vp, vp, u, i, i, vp, u, u, i, i)(d, vis, 24, 2, 0, C.cast(buf, vp), S, S, 32, 0)
put = fn(X, "XPutImage", i, vp, ul, vp, vp, i, i, i, i, u, u)
get = fn(X, "XGetImage", vp, vp, ul, i, i, u, u, ul, i); dest = getattr(X, "XDestroyImage"); dest.argtypes = [vp]
K = C.CDLL("libcairo.so.2"); db = C.c_double
cs = fn(K, "cairo_xlib_surface_create", vp, vp, ul, vp, i, i)(d, win, vis, S, S); cr = fn(K, "cairo_create", vp, vp)(cs)
fn(K, "cairo_select_font_face", None, vp, C.c_char_p, i, i)(cr, b"monospace", 0, 0); fn(K, "cairo_set_font_size", None, vp, db)(cr, 16.)
fn(K, "cairo_set_source_rgb", None, vp, db, db, db)(cr, 1., 1., 1.)
mv = fn(K, "cairo_move_to", None, vp, db, db); show = fn(K, "cairo_show_text", None, vp, C.c_char_p); cflush = fn(K, "cairo_surface_flush", None, vp); dirty = fn(K, "cairo_surface_mark_dirty", None, vp)
def text(x, y, s): dirty(cs); mv(cr, float(x), float(y)); show(cr, s); cflush(cs)
line = b"The quick brown fox jumps over the lazy dog 0123456789 #!/bin/sh"
def full(k): fg(d, gc, k * 0x10305); rect(d, win, gc, 0, 0, S, S)
def small(k):
    fg(d, gc, k * 0x10305)
    for j in range(100): rect(d, win, gc, (j % 10) * 70, (j // 10) * 70, 60, 60)
def scroll(k): copy(d, win, win, gc, 0, 18, S, S - 18, 0, 0); fg(d, gc, 0); rect(d, win, gc, 0, S - 18, S, 18); text(2, S - 4, line)
def page(k):
    fg(d, gc, 0); rect(d, win, gc, 0, 0, S, S)
    for y in range(38): text(2, 16 + y * 18, line)
def image(k): put(d, win, gc, img, 0, 0, 0, 0, S, S)
def read(k): dest(get(d, win, 0, 0, S, S, 0xffffffff, 2))
xpid = int(sys.argv[1]) if len(sys.argv) > 1 else 0
def cpu():
    if not xpid: return 0.
    a = open("/proc/%d/stat" % xpid).read().rsplit(")", 1)[1].split(); return (int(a[11]) + int(a[12])) / 100.
one = []
for name, op in (("fill 700x700", full), ("100 fills 60x60", small), ("scroll a line of text", scroll), ("page of text", page), ("image 700x700", image), ("read back 700x700", read)):
    rd = lambda: dest(get(d, win, 0, 0, 1, 1, 0xffffffff, 2))   # waits until it is really drawn
    op(0); rd(); t0 = time.monotonic(); c0 = cpu(); k = 0
    while time.monotonic() - t0 < 2:
        op(k); k += 1
        if k % 10 == 0: rd()
    rd(); dt = time.monotonic() - t0
    print("%-24s %8.1f a second   X server %3.0f%% of one core" % (name, k / dt, 100 * (cpu() - c0) / dt), flush=True)
