#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""GPU pictures straight to the Q5's panel: freedreno draws, rainier_kms flips.

kms_gl.py [seconds]   root, LD_LIBRARY_PATH=/opt/mesa-fd225/usr/local/lib
"""
import ctypes as C, os, sys, time, select, glob
D = C.CDLL("libdrm.so.2"); E = C.CDLL("libEGL.so.1"); G = C.CDLL("libgbm.so.1"); L = C.CDLL("libGLESv2.so.2")
vp, i, u, f = C.c_void_p, C.c_int, C.c_uint, C.c_float
def fn(lib, n, r, *a):
    x = getattr(lib, n); x.restype = r; x.argtypes = a; return x
sec = float(sys.argv[1]) if len(sys.argv) > 1 else 5
W = H = 720
class Ver(C.Structure): _fields_ = [("a", i), ("b", i), ("c", i), ("nl", i), ("name", C.c_char_p)]
fd = -1
for p in sorted(glob.glob("/dev/dri/card*")):
    d = os.open(p, os.O_RDWR | os.O_CLOEXEC)
    if fn(D, "drmGetVersion", C.POINTER(Ver), i)(d).contents.name == b"rainier": fd = d; print("display:", p); break
    os.close(d)
assert fd >= 0, "rainier_kms is not loaded"
class Mode(C.Structure): _fields_ = [("clock", u), ("t", C.c_uint16 * 10), ("vrefresh", u), ("flags", u), ("type", u), ("name", C.c_char * 32)]
class Res(C.Structure): _fields_ = [("nfb", i), ("fbs", vp), ("ncrtc", i), ("crtcs", C.POINTER(u)), ("nconn", i), ("conns", C.POINTER(u))]
class Conn(C.Structure): _fields_ = [("id", u), ("enc", u), ("type", u), ("tid", u), ("status", u), ("mmw", u), ("mmh", u), ("sub", u), ("nmodes", i), ("modes", C.POINTER(Mode))]
res = fn(D, "drmModeGetResources", C.POINTER(Res), i)(fd).contents
conn = fn(D, "drmModeGetConnector", C.POINTER(Conn), i, u)(fd, res.conns[0]).contents
crtc = res.crtcs[0]; mode = conn.modes[0]; print("mode:", mode.name.decode(), mode.vrefresh, "Hz")
gbm = fn(G, "gbm_create_device", vp, i)(fd); assert gbm, "gbm"
E.eglGetProcAddress.restype = vp
dpy = C.CFUNCTYPE(vp, u, vp, vp)(E.eglGetProcAddress(b"eglGetPlatformDisplayEXT"))(0x31D7, gbm, None)
assert fn(E, "eglInitialize", i, vp, vp, vp)(dpy, None, None), "eglInitialize"
E.eglBindAPI(0x30A0)
gs = fn(G, "gbm_surface_create", vp, vp, u, u, u, u)(gbm, W, H, 0x34325258, 5); assert gs, "gbm surface"
cfg = (vp * 64)(); n = i(); attr = fn(E, "eglGetConfigAttrib", i, vp, vp, i, vp)
fn(E, "eglChooseConfig", i, vp, vp, vp, i, vp)(dpy, (i * 5)(0x3040, 4, 0x3033, 4, 0x3038), cfg, 64, C.byref(n))
sel = None
for k in range(n.value):
    v = i(); attr(dpy, cfg[k], 0x302E, C.byref(v))
    if v.value == 0x34325258: sel = cfg[k]; break
assert sel, "no XRGB8888 config"
surf = fn(E, "eglCreateWindowSurface", vp, vp, vp, vp, vp)(dpy, sel, gs, None); assert surf, "surface"
ctx = fn(E, "eglCreateContext", vp, vp, vp, vp, vp)(dpy, sel, None, (i * 3)(0x3098, 2, 0x3038))
assert fn(E, "eglMakeCurrent", i, vp, vp, vp, vp)(dpy, surf, surf, ctx)
print("renderer:", fn(L, "glGetString", C.c_char_p, u)(0x1F01).decode())
swap = fn(E, "eglSwapBuffers", i, vp, vp); lock = fn(G, "gbm_surface_lock_front_buffer", vp, vp); rel = fn(G, "gbm_surface_release_buffer", None, vp, vp)
class Hnd(C.Union): _fields_ = [("p", vp), ("u32", C.c_uint32), ("u64", C.c_uint64)]
hnd = fn(G, "gbm_bo_get_handle", Hnd, vp); st = fn(G, "gbm_bo_get_stride", u, vp)
fn(L, "glClearColor", None, f, f, f, f); fn(L, "glUniform1f", None, i, f)
def sh(t, s):
    h = L.glCreateShader(t); L.glShaderSource(h, 1, C.byref(C.c_char_p(s)), None); L.glCompileShader(h); return h
pr = L.glCreateProgram()
L.glAttachShader(pr, sh(0x8B31, b"attribute vec4 p; varying vec2 v; void main(){gl_Position=p; v=p.xy;}"))
L.glAttachShader(pr, sh(0x8B30, b"precision mediump float; varying vec2 v; uniform float k; void main(){float d=length(v);"
    b"gl_FragColor=vec4(0.5+0.5*sin(d*12.0-k),0.5+0.5*sin(v.x*6.0+k),0.5+0.5*sin(v.y*6.0+k*0.7),1.0);}"))
L.glBindAttribLocation(pr, 0, b"p"); L.glLinkProgram(pr); L.glUseProgram(pr); loc = L.glGetUniformLocation(pr, b"k")
quad = (f * 16)(-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1)
L.glVertexAttribPointer(0, 4, 0x1406, 0, 0, C.cast(quad, vp)); L.glEnableVertexAttribArray(0); L.glViewport(0, 0, W, H)
fbs = {}
def frame(t):
    L.glUniform1f(loc, t * 3.0); L.glDrawArrays(5, 0, 4); assert swap(dpy, surf); bo = lock(gs); h = hnd(bo).u32
    if bo not in fbs:
        r = u(); e = fn(D, "drmModeAddFB2", i, i, u, u, u, vp, vp, vp, vp, u)(fd, W, H, 0x34325258, (u * 4)(h), (u * 4)(st(bo)), (u * 4)(), C.byref(r), 0)
        assert e == 0, "AddFB2 %d" % e
        fbs[bo] = r.value; print("buffer %d: stride %d" % (len(fbs), st(bo)))
    return bo
bo = frame(0.); e = fn(D, "drmModeSetCrtc", i, i, u, u, u, u, vp, i, vp)(fd, crtc, fbs[bo], 0, 0, C.byref(u(res.conns[0])), 1, C.byref(mode))
assert e == 0, "SetCrtc %d" % e
flip = fn(D, "drmModePageFlip", i, i, u, u, u, vp); t0 = time.monotonic(); c0 = time.process_time(); k = 0; worst = 0; last = t0
while time.monotonic() - t0 < sec:
    nb = frame(time.monotonic() - t0); e = flip(fd, crtc, fbs[nb], 1, None); assert e == 0, "flip %d" % e
    assert select.select([fd], [], [], 2)[0], "no flip event in 2 s"
    os.read(fd, 1024); rel(gs, bo); bo = nb; k += 1; now = time.monotonic(); worst = max(worst, now - last); last = now
dt = time.monotonic() - t0
print("%d frames in %.1f s: %.1f a second, longest gap %.0f ms, CPU %.0f%% of one core, GL error 0x%x" % (k, dt, k / dt, worst * 1e3, 100 * (time.process_time() - c0) / dt, L.glGetError()))
