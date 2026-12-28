#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Adreno 225 edge test on the Q5: rectangles must cover exactly their pixels.

Renders with freedreno into a GBM surface on /dev/dri/renderD128 and checks
pixels through the DMA-BUF (a2xx has no glReadPixels).  Root, with
LD_LIBRARY_PATH=/opt/mesa-fd225/usr/local/lib.  --show also copies the last
picture to /dev/fb0.
"""
import ctypes as C, mmap, os, sys, time, struct, fcntl
E = C.CDLL("libEGL.so.1"); G = C.CDLL("libgbm.so.1"); L = C.CDLL("libGLESv2.so.2")
vp, i, u, f = C.c_void_p, C.c_int, C.c_uint, C.c_float
def fn(lib, n, r, *a):
    x = getattr(lib, n); x.restype = r; x.argtypes = a; return x
W = H = 720
fd = os.open("/dev/dri/renderD128", os.O_RDWR | os.O_CLOEXEC)
gbm = fn(G, "gbm_create_device", vp, i)(fd)
E.eglGetProcAddress.restype = vp
dpy = C.CFUNCTYPE(vp, u, vp, vp)(E.eglGetProcAddress(b"eglGetPlatformDisplayEXT"))(0x31D7, gbm, None)
assert fn(E, "eglInitialize", i, vp, vp, vp)(dpy, None, None)
E.eglBindAPI(0x30A0)
gs = fn(G, "gbm_surface_create", vp, vp, u, u, u, u)(gbm, W, H, 0x34325258, 4)
cfg = (vp * 64)(); n = i()
at = (i * 7)(0x3040, 4, 0x3025, 16, 0x3033, 4, 0x3038)
assert fn(E, "eglChooseConfig", i, vp, vp, vp, i, vp)(dpy, at, cfg, 64, C.byref(n)) and n.value
surf = None
for k in range(n.value):
    surf = fn(E, "eglCreateWindowSurface", vp, vp, vp, vp, vp)(dpy, cfg[k], gs, None)
    if surf: break
assert surf, "no config with depth"
ctx = fn(E, "eglCreateContext", vp, vp, vp, vp, vp)(dpy, cfg[k], None, (i * 3)(0x3098, 2, 0x3038))
assert fn(E, "eglMakeCurrent", i, vp, vp, vp, vp)(dpy, surf, surf, ctx)
swap = fn(E, "eglSwapBuffers", i, vp, vp)
lock = fn(G, "gbm_surface_lock_front_buffer", vp, vp)
rel = fn(G, "gbm_surface_release_buffer", None, vp, vp)
bofd = fn(G, "gbm_bo_get_fd", i, vp); stride = fn(G, "gbm_bo_get_stride", u, vp)
fn(L, "glClearColor", None, f, f, f, f); fn(L, "glUniform1f", None, i, f)
fn(L, "glClearDepthf", None, f)
gstr = fn(L, "glGetString", C.c_char_p, u)
print(gstr(0x1F01).decode(), "|", gstr(0x1F02).decode())
def shader(t, s):
    h = L.glCreateShader(t); b = s.encode()
    L.glShaderSource(h, 1, C.byref(C.c_char_p(b)), None); L.glCompileShader(h)
    ok = i(); L.glGetShaderiv(h, 0x8B81, C.byref(ok))
    if not ok.value:
        m = C.create_string_buffer(2000); L.glGetShaderInfoLog(h, 2000, None, m); raise SystemExit(m.value)
    return h
def prog(v, fr):
    p = L.glCreateProgram(); L.glAttachShader(p, shader(0x8B31, v)); L.glAttachShader(p, shader(0x8B30, "precision mediump float;" + fr))
    L.glBindAttribLocation(p, 0, b"p"); L.glBindAttribLocation(p, 1, b"c"); L.glLinkProgram(p)
    ok = i(); L.glGetProgramiv(p, 0x8B82, C.byref(ok)); assert ok.value, "link"
    return p
VS = "attribute vec4 p; attribute vec4 c; varying vec4 v; void main(){gl_Position=p; v=c;}"
pcol = prog(VS, "varying vec4 v; void main(){gl_FragColor=v;}")
ptex = prog(VS, "varying vec4 v; uniform sampler2D t; void main(){gl_FragColor=texture2D(t,v.xy);}")
pmath = prog(VS, "varying vec4 v; uniform float k; void main(){vec2 q=v.xy*2.0-1.0; float d=length(q);"
             "gl_FragColor=vec4(0.5+0.5*sin(d*20.0+k), step(d,0.5), v.x, 1.0);}")
keep = []
def tri(verts, mode=5):
    a = (f * len(verts))(*verts); keep[:] = [a]; b = C.addressof(a)
    L.glVertexAttribPointer(0, 4, 0x1406, 0, 32, vp(b)); L.glVertexAttribPointer(1, 4, 0x1406, 0, 32, vp(b + 16))
    L.glEnableVertexAttribArray(0); L.glEnableVertexAttribArray(1)
    L.glDrawArrays(mode, 0, len(verts) // 8)
def quad(cols, x0=-1., y0=-1., x1=1., y1=1., z=0.):
    v = []
    for (x, y), c in zip(((x0, y0), (x1, y0), (x0, y1), (x1, y1)), cols): v += [x, y, z, 1.] + list(c)
    tri(v)
UV = [(0., 0., 0., 1.), (1., 0., 0., 1.), (0., 1., 0., 1.), (1., 1., 0., 1.)]
def clear(r=0., g=0., b=0.):
    L.glClearColor(r, g, b, 1.); L.glClear(0x4100)
SYNC = 0x40086200
def grab():
    e = L.glGetError(); assert swap(dpy, surf); bo = lock(gs); d = bofd(bo); st = stride(bo)
    m = mmap.mmap(d, st * H, mmap.MAP_SHARED, mmap.PROT_READ)
    fcntl.ioctl(d, SYNC, struct.pack("Q", 1)); raw = m[:st * H]; fcntl.ioctl(d, SYNC, struct.pack("Q", 5))
    m.close(); os.close(d); rel(gs, bo)
    if e: print("  GL error 0x%x" % e)
    return raw, st
def px(img, x, y):       # x right, y up as in GL; returns r,g,b
    raw, st = img; o = (H - 1 - y) * st + x * 4; return raw[o + 2], raw[o + 1], raw[o]
bad = 0
def check(name, img, pts, tol=10):
    global bad
    res = [(p, px(img, *p), e) for p, e in pts]
    ok = all(all(abs(a - b) <= tol for a, b in zip(g, e)) for _, g, e in res)
    bad += not ok; print("%-9s %s" % (name, "OK" if ok else "WRONG"))
    if not ok:
        for r in res: print("    at %s got %s expected %s" % r)
L.glViewport(0, 0, W, H)
last = None
def t_gradient():
    clear(); L.glUseProgram(pcol); quad([(1., 0., 0., 1.), (0., 1., 0., 1.), (1., 0., 1., 1.), (0., 1., 1., 1.)])
    check("gradient", grab(), [((3, 3), (253, 1, 1)), ((716, 3), (1, 253, 1)), ((360, 360), (127, 127, 127)), ((3, 716), (253, 1, 253))])
def mktex(size, data, filt=0x2600):
    t = u(); L.glGenTextures(1, C.byref(t)); L.glBindTexture(0x0DE1, t)
    for k, v in ((0x2801, filt), (0x2800, filt), (0x2802, 0x812F), (0x2803, 0x812F)): L.glTexParameteri(0x0DE1, k, v)
    L.glPixelStorei(0x0CF5, 1); L.glTexImage2D(0x0DE1, 0, 0x1908, size, size, 0, 0x1908, 0x1401, data); return t
def t_texture():
    # 4x4 blocks of a 256 texture, every block its own colour
    s = 256; d = bytearray()
    for y in range(s):
        for x in range(s): d += bytes(((x // 64) * 80, (y // 64) * 80, 200 if (x // 64 + y // 64) & 1 else 0, 255))
    mktex(s, bytes(d)); clear(); L.glUseProgram(ptex); quad(UV)
    img = grab()
    check("texture", img, [((90 + 180 * a, 90 + 180 * b), (a * 80, b * 80, 200 if (a + b) & 1 else 0)) for a in range(4) for b in range(4)])
def t_blend():
    clear(0., 0., 1.); L.glUseProgram(pcol); L.glEnable(0x0BE2); L.glBlendFunc(0x0302, 0x0303)
    quad([(1., 0., 0., .5)] * 4, -.5, -.5, .5, .5); L.glDisable(0x0BE2)
    check("blending", grab(), [((360, 360), (127, 0, 127)), ((50, 50), (0, 0, 255))])
def t_depth():
    L.glClearDepthf(1.); L.glEnable(0x0B71); L.glDepthFunc(0x0201); clear(); L.glUseProgram(pcol)
    quad([(0., 1., 0., 1.)] * 4, -.5, -.5, .5, .5, z=-.5); quad([(1., 0., 0., 1.)] * 4, z=.5)
    L.glDisable(0x0B71)
    check("depth", grab(), [((360, 360), (0, 255, 0)), ((50, 50), (255, 0, 0))])
def t_math():
    global last
    clear(); L.glUseProgram(pmath); L.glUniform1f(L.glGetUniformLocation(pmath, b"k"), 0.); quad(UV); last = grab()
    check("shader", last, [((360, 360), (127, 255, 127)), ((20, 360), (px(last, 20, 360)[0], 0, 7))])

# edges: rectangles at whole pixels must cover exactly their pixels
import random
random.seed(5)
cases = [(0,0,720,720,0), (0,23,720,697,0), (0,0,720,720,1), (0,23,720,697,1), (100,100,500,500,0), (383,255,3,3,0), (0,0,384,256,0), (384,256,336,464,0)]
cases += [(x, y, random.randint(1, 720 - x), random.randint(1, 720 - y), k & 1) for k in range(int((sys.argv + ["40"])[1])) for x, y in [(random.randint(0, 700), random.randint(0, 700))]]
nbad = 0
for x, y, w, h, sc in cases:
    clear(); L.glUseProgram(pcol)
    if sc: L.glEnable(0x0C11); L.glScissor(x, 720 - y - h, w, h); quad([(1., 1., 1., 1.)] * 4); L.glDisable(0x0C11)
    else: quad([(1., 1., 1., 1.)] * 4, x / 360. - 1, 1 - (y + h) / 360., (x + w) / 360. - 1, 1 - y / 360.)
    raw, st = grab(); err = []
    on = b"\xff" * w
    for r in range(720):
        l = raw[r * st:r * st + 2880:4]
        want = bytes(x) + on + bytes(720 - x - w) if y <= r < y + h else bytes(720)
        if l != want:
            c = [j for j in range(720) if l[j] != want[j]]; err.append((r, c[0], c[-1], len(c)))
    if err: nbad += 1; print("%s x %d y %d w %d h %d: %d bad rows, first (row, from, to, n) %s last %s" % ("scissor" if sc else "quad", x, y, w, h, len(err), err[0], err[-1]))
print("%d of %d wrong" % (nbad, len(cases)))
