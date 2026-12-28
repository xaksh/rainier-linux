# GPU (Adreno 225)

State of 2026-12-28, kernel #32 on the Q5 (`SQR100-3`, R094).

`q5-desktop sway` starts a desktop drawn by the GPU, `q5-desktop i3` goes back to the one drawn by
the CPU. The choice is kept for the next start. If Sway ends within 20 s, i3 comes instead.

## What works

| Part | State |
| --- | --- |
| `msm.ko` (GPU only, `separate_gpu_kms=1`) | VERIFIED: loads by hand with `modprobe msm`, `/dev/dri/renderD128` |
| Mesa 25.0.7 with `mesa/patches/0001` and `0002` in `/opt/mesa-fd225` | VERIFIED: OpenGL ES 2.0, renderer FD225 |
| Drawing (`tools/gpu-test/gl_test.py`) | VERIFIED by reading pixels back: varyings, textures, blending, depth, per-pixel maths |
| `kernel/rainier_kms.c` | VERIFIED: GPU buffers on the scanout without a copy, 600 frames in 10.0 s, longest gap 17 ms, 4 % of one core |
| fb0/blank while the GPU flips | VERIFIED once: 1 s dark, no stuck flip, 60 Hz again after it |
| The picture as seen by eye | UNKNOWN, only registers, vsync counts and buffers were checked |
| Suspend with `msm` loaded | VERIFIED once: crystals off, all drawing tests pass afterwards |
| Suspend with Sway running | VERIFIED once, about 2 s on USB power: crystals off (count 7 to 8), Sway, touch, Wi-Fi and all drawing tests work afterwards. Kernel #33, on USB power: 6 of 6 suspends of 5 s and one of 331 s, the same checks pass after them (VERIFIED). On battery: UNKNOWN |
| Sway 1.10.1 (`rootfs-overlay/etc/sway`, `q5-start-sway`) | VERIFIED through the phone's own input devices and pictures of the scanout: typing, taps, swipes, rofi, workspaces, screenshot, power button, switching to i3 and back |

Speed at 720x720 and 128 MHz: clear 536, one full-screen texture 202, per-pixel shader 133,
four blended textures 71 frames a second.

Sway with foot against i3 with xfce4-terminal (`tools/gpu-test/term_bench.py` in a terminal, one run each, both cores = 100 %):

| | Sway, GPU | i3, CPU |
| --- | --- | --- |
| idle | 3 % | 1 % |
| 20,000 lines at once | 0.93 s | 1.36 s |
| scroll one line 60 times a second | 13 % | 35 % |
| redraw the screen 60 times a second | 25 % | 37 % |

The terminals differ, so this compares the desktops as used, not only GPU against CPU.

## Sway

- Sway loads its own Mesa from `/opt/mesa-fd225`, programs another one, see below.
- X11 programs (rofi) run in Xwayland with `-shm` and are drawn by the CPU.
- There is no udevd: `q5-start-sway` writes the device types libinput needs to `/run/udev/data`.
- `q5-touchd` turns the touchscreen into a virtual pointer and keyboard. It also ignored most taps
  away from the last touch, under i3 too; fixed.

## Programs

Wayland programs draw with the GPU since 2026-12-28, through EGL with OpenGL ES 2 or desktop OpenGL.
Their Mesa is the same source and patches in `/opt/mesa-fd225-apps`. Debian's libEGL finds it through
`/usr/share/glvnd/egl_vendor.d/40_fd225.json`, so nothing has to be set. X11 programs, also in i3,
go on to Debian's Mesa and the CPU (VERIFIED in Xwayland, with and without `WAYLAND_DISPLAY`).

- glmark2 `--validate`: 19 of 22 scenes correct, the other 3 have no check (VERIFIED).
- glmark2 `build` at 720x600: 155 frames a second, 15 with llvmpipe.
- The vendor name has to differ from Debian's. As `libEGL_mesa.so.0` ours was taken for both
  and X11 programs with EGL got no display.
- Without `/dev/dri` a Wayland program fails instead of using the CPU. Sway does not run then either.
- Of the installed programs only `camera` gains: foot, rofi and xfce4-terminal draw with the CPU.

Camera preview (`CAMERA_CPU=1` is the old way through Xwayland), rear, 20 frames a second in the dark:

| | GPU | CPU |
| --- | --- | --- |
| both cores | 22 % | 52 % |
| camera, of one core | 48 % | 90 % |

Same raw frame drawn both ways: mean colours within 0.3 of 255.

Built for armhf against Debian's libwayland, wayland-protocols and libglvnd packages with:

```
meson setup build-apps --cross-file armhf.txt -Dprefix=/opt/mesa-fd225-apps -Dlibdir=lib \
  -Dbuildtype=debugoptimized -Db_ndebug=if-release -Dgallium-drivers=freedreno -Dvulkan-drivers= \
  -Dllvm=disabled -Dplatforms=wayland -Dglx=disabled -Degl=enabled -Dgbm=enabled -Dgles1=disabled \
  -Dgles2=enabled -Dopengl=true -Dxmlconfig=disabled -Dglvnd=enabled -Dglvnd-vendor-name=fd225 \
  -Dc_link_args=-Wl,-rpath,/opt/mesa-fd225-apps/lib -Dcpp_link_args=-Wl,-rpath,/opt/mesa-fd225-apps/lib
```

## rainier_kms

A DRM display device on top of the scanout `rainier_fb` runs. It writes the RGB1 address,
stride and flush, takes the MDP vsync interrupt, and passes display-off to `fb_blank`.
`rainier_fb` keeps the panel, DSI and suspend work. Without a DRM client fb0 is shown.
Sway leaves its last frame up when it exits, so the driver goes back to fb0 on the last close.
Without that i3 ran unseen behind a still picture (fixed 2026-12-28;
`tools/gpu-test/sway_switch.sh`). Check the panel with `q5-scanshot`, not with `scrot`.
Mesa finds the GPU for it through kmsro; no change was needed for that.

Since kernel #33 it is built with the kernel (`CONFIG_RAINIER_KMS=m`, patch 17) and stays when
`scripts/kexec-q5.sh` installs new modules. It turns on `CONFIG_DRM_GEM_DMA_HELPER`, which changes
the checksums of 47 framebuffer and DRM symbols: `msm.ko` and `rainier_kms.ko` from #33 on do not
load on #32 and older.

## Problems

- **`rmmod msm` oopses** (`msm_drm_uninit+0x14`, NULL pointer) and leaves the module stuck
  until a restart. Do not unload it.
- **Xorg with glamor aborts**: Mesa's a2xx compiler runs out of registers
  (`ir2_ra.c:151`, `idx != 64`) while glamor builds its shaders.
- Glamor would probably not make the present desktop faster (INFERRED). `xbench.py` on today's
  X server, drawn by the CPU: fill 2,646, scroll 779, 700x700 image 309 a second. The GPU
  manages 536 clears and 202 full-screen textures.
- The clock is 128 MHz from PLL8. The clock table goes to 400 MHz from PLL2; that needs a
  higher VDD_DIG, not read or tried on the Q5.
- After that oops a `q5-kexec` restart hangs in `device_shutdown`, on the GPU's device lock.
  Releasing the lock from a small module let it go on (VERIFIED once, 2026-12-28).
