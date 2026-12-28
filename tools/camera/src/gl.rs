// SPDX-License-Identifier: MIT
//! The preview drawn by the GPU (Adreno 225, OpenGL ES 2): it unpacks the raw frame,
//! does the colours of `isp::Preview` and scales. The libraries are loaded while
//! running, so that the program also starts without them.

use crate::cam::Mode;
use crate::isp::{Balance, WHITE};
use crate::ui::{H, VIEW_H, W};
use std::ffi::{c_char, c_int, c_uint, c_void, CStr, CString};
use std::ptr::{null, null_mut};

type P = *mut c_void;

macro_rules! library {
    ($name:ident, $so:literal, $($f:ident($($t:ty),*) $(-> $r:ty)?;)*) => {
        #[allow(non_snake_case)]
        struct $name { $($f: unsafe extern "C" fn($($t),*) $(-> $r)?,)* }
        impl $name {
            fn load() -> Result<$name, String> {
                unsafe {
                    let so = CString::new($so).unwrap();
                    let lib = libc::dlopen(so.as_ptr(), libc::RTLD_NOW);
                    if lib.is_null() {
                        return Err(format!("no {}", $so));
                    }
                    Ok($name { $($f: {
                        let p = libc::dlsym(lib, concat!(stringify!($f), "\0").as_ptr().cast());
                        if p.is_null() {
                            return Err(format!("no {} in {}", stringify!($f), $so));
                        }
                        std::mem::transmute::<P, unsafe extern "C" fn($($t),*) $(-> $r)?>(p)
                    },)* })
                }
            }
        }
    };
}

library!(WlEgl, "libwayland-egl.so.1", wl_egl_window_create(P, c_int, c_int) -> P; wl_egl_window_destroy(P););

library!(Egl, "libEGL.so.1",
    eglGetDisplay(P) -> P;
    eglInitialize(P, *mut c_int, *mut c_int) -> c_uint;
    eglTerminate(P) -> c_uint;
    eglChooseConfig(P, *const c_int, *mut P, c_int, *mut c_int) -> c_uint;
    eglCreateWindowSurface(P, P, P, *const c_int) -> P;
    eglDestroySurface(P, P) -> c_uint;
    eglCreateContext(P, P, P, *const c_int) -> P;
    eglMakeCurrent(P, P, P, P) -> c_uint;
    eglSwapInterval(P, c_int) -> c_uint;
    eglSwapBuffers(P, P) -> c_uint;
);

library!(Gl, "libGLESv2.so.2",
    glGetString(c_uint) -> *const c_char;
    glGetError() -> c_uint;
    glCreateShader(c_uint) -> c_uint;
    glShaderSource(c_uint, c_int, *const *const c_char, *const c_int);
    glCompileShader(c_uint);
    glCreateProgram() -> c_uint;
    glAttachShader(c_uint, c_uint);
    glBindAttribLocation(c_uint, c_uint, *const c_char);
    glLinkProgram(c_uint);
    glGetProgramiv(c_uint, c_uint, *mut c_int);
    glUseProgram(c_uint);
    glGetUniformLocation(c_uint, *const c_char) -> c_int;
    glUniform1f(c_int, f32);
    glUniform2f(c_int, f32, f32);
    glUniform3f(c_int, f32, f32, f32);
    glUniform4f(c_int, f32, f32, f32, f32);
    glGenTextures(c_int, *mut c_uint);
    glBindTexture(c_uint, c_uint);
    glTexParameteri(c_uint, c_uint, c_int);
    glTexImage2D(c_uint, c_int, c_int, c_int, c_int, c_int, c_uint, c_uint, *const c_void);
    glTexSubImage2D(c_uint, c_int, c_int, c_int, c_int, c_int, c_uint, c_uint, *const c_void);
    glGenFramebuffers(c_int, *mut c_uint);
    glBindFramebuffer(c_uint, c_uint);
    glFramebufferTexture2D(c_uint, c_uint, c_uint, c_uint, c_int);
    glCheckFramebufferStatus(c_uint) -> c_uint;
    glViewport(c_int, c_int, c_int, c_int);
    glClearColor(f32, f32, f32, f32);
    glClear(c_uint);
    glEnable(c_uint);
    glDisable(c_uint);
    glBlendFunc(c_uint, c_uint);
    glEnableVertexAttribArray(c_uint);
    glVertexAttribPointer(c_uint, c_int, c_uint, u8, c_int, *const c_void);
    glDrawArrays(c_uint, c_int, c_int);
);

const TEX: c_uint = 0x0de1;
const RGBA: c_uint = 0x1908;
const BYTE: c_uint = 0x1401;
const NEAREST: c_int = 0x2600;
const LINEAR: c_int = 0x2601;
const FB: c_uint = 0x8d40;
const BLEND: c_uint = 0x0be2;

/// `at` is 0 to 1 across what is drawn, `uv` = at * scale.xy + scale.zw.
const VERTEX: &str = "
attribute vec2 at;
uniform vec4 scale;
varying vec2 uv;
void main() {
    uv = at * scale.xy + scale.zw;
    gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
}";

/// One pixel from every 2x2 group. Six 10-bit samples are in 8 bytes, that is two texels.
const DEVELOP: &str = "
precision highp float;
uniform sampler2D tex;
uniform vec2 size;
uniform float black;
uniform vec3 gain;
varying vec2 uv;
vec2 pair(vec4 a, vec4 b, vec3 which) {
    vec3 first = vec3(a.x + mod(a.y, 4.0) * 256.0, floor(a.z / 16.0) + mod(a.w, 64.0) * 16.0, b.y + mod(b.z, 4.0) * 256.0);
    vec3 second = vec3(floor(a.y / 4.0) + mod(a.z, 16.0) * 64.0, floor(a.w / 64.0) + b.x * 4.0, floor(b.z / 4.0) + mod(b.w, 16.0) * 64.0);
    return vec2(dot(first, which), dot(second, which));
}
void main() {
    vec2 o = floor(uv);
    float six = floor((o.x + 0.5) / 3.0);
    float k = o.x - 3.0 * six;
    vec3 which = vec3(k < 0.5, k > 0.5 && k < 1.5, k > 1.5);
    vec2 a = vec2(2.0 * six + 0.5, 2.0 * o.y + 0.5) / size;
    vec2 step = 1.0 / size;
    vec4 t0 = floor(texture2D(tex, a) * 255.0 + 0.5);
    vec4 t1 = floor(texture2D(tex, a + vec2(step.x, 0.0)) * 255.0 + 0.5);
    vec4 t2 = floor(texture2D(tex, a + vec2(0.0, step.y)) * 255.0 + 0.5);
    vec4 t3 = floor(texture2D(tex, a + step) * 255.0 + 0.5);
    vec2 gr = pair(t0, t1, which);
    vec2 bg = pair(t2, t3, which);
    vec3 c = (vec3(gr.y, floor((gr.x + bg.y) * 0.5), bg.x) - black) * gain;
    float l = dot(c, vec3(0.3125, 0.5625, 0.125));
    c = clamp(l + (c - l) * 1.5, 0.0, 1.0);
    vec3 low = 12.92 * c;
    vec3 high = 1.055 * pow(max(c, 0.0001), vec3(1.0 / 2.4)) - 0.055;
    c = mix(high, low, vec3(lessThanEqual(c, vec3(0.0031308))));
    c += 0.12 * (c * c * (3.0 - 2.0 * c) - c);
    gl_FragColor = vec4(c, 1.0);
}";

const COPY: &str = "
precision mediump float;
uniform sampler2D tex;
varying highp vec2 uv;
void main() { gl_FragColor = texture2D(tex, uv); }";

/// The canvas is 0xAARRGGBB, so blue is its first byte.
const LAYER: &str = "
precision mediump float;
uniform sampler2D tex;
varying highp vec2 uv;
void main() { gl_FragColor = texture2D(tex, uv).bgra; }";

struct Program {
    id: c_uint,
    scale: c_int,
}

pub struct Screen {
    wl_egl: WlEgl,
    egl: Egl,
    gl: Gl,
    display: P,
    window: P,
    surface: P,
    develop: Program,
    copy: Program,
    layer: Program,
    /// raw frames, one after the other, so that none waits for the GPU
    raws: [c_uint; 3],
    next: usize,
    picture: c_uint,
    canvas: c_uint,
    fb: c_uint,
    mode: Option<&'static Mode>,
}

impl Screen {
    /// `display` and `surface` are Wayland's own.
    pub fn open(display: P, surface: P) -> Result<Screen, String> {
        let (wl_egl, egl, gl) = (WlEgl::load()?, Egl::load()?, Gl::load()?);
        unsafe {
            let d = (egl.eglGetDisplay)(display);
            if d.is_null() || (egl.eglInitialize)(d, null_mut(), null_mut()) == 0 {
                return Err("no EGL".into());
            }
            // window, OpenGL ES 2, 8 bits each, no alpha
            let want = [0x3033, 4, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 0, 0x3038];
            let (mut config, mut n) = (null_mut(), 0);
            (egl.eglChooseConfig)(d, want.as_ptr(), &mut config, 1, &mut n);
            let context = if n > 0 { (egl.eglCreateContext)(d, config, null_mut(), [0x3098, 2, 0x3038].as_ptr()) } else { null_mut() };
            if context.is_null() {
                (egl.eglTerminate)(d);
                return Err("no OpenGL ES 2".into());
            }
            let window = (wl_egl.wl_egl_window_create)(surface, W as c_int, H as c_int);
            let s = (egl.eglCreateWindowSurface)(d, config, window, null());
            let fail = |why: String| {
                (egl.eglMakeCurrent)(d, null_mut(), null_mut(), null_mut());
                if !s.is_null() {
                    (egl.eglDestroySurface)(d, s);
                }
                (wl_egl.wl_egl_window_destroy)(window);
                (egl.eglTerminate)(d);
                Err(why)
            };
            if s.is_null() || (egl.eglMakeCurrent)(d, s, s, context) == 0 {
                return fail("no EGL window".into());
            }
            let name = CStr::from_ptr((gl.glGetString)(0x1f01)).to_string_lossy().into_owned();
            if name.contains("llvmpipe") || name.contains("softpipe") {
                return fail(format!("{name} is not a GPU"));
            }
            // hidden windows must not block; the app watches the frame callbacks
            (egl.eglSwapInterval)(d, 0);
            let programs = [DEVELOP, COPY, LAYER].map(|f| program(&gl, f));
            let [Ok(develop), Ok(copy), Ok(layer)] = programs else { return fail("the GPU does not take the shaders".into()) };
            static QUAD: [f32; 8] = [0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0, 1.0];
            (gl.glEnableVertexAttribArray)(0);
            (gl.glVertexAttribPointer)(0, 2, 0x1406, 0, 0, QUAD.as_ptr().cast());
            let mut t = [0; 5];
            (gl.glGenTextures)(5, t.as_mut_ptr());
            let mut fb = 0;
            (gl.glGenFramebuffers)(1, &mut fb);
            let me = Screen {
                wl_egl, egl, gl, display: d, window, surface: s, develop, copy, layer,
                raws: [t[0], t[1], t[2]], next: 0, picture: t[3], canvas: t[4], fb, mode: None,
            };
            me.texture(me.canvas, W, H, NEAREST);
            (me.gl.glBlendFunc)(1, 0x0303);
            Ok(me)
        }
    }

    unsafe fn texture(&self, t: c_uint, w: usize, h: usize, filter: c_int) {
        let gl = &self.gl;
        (gl.glBindTexture)(TEX, t);
        for (k, v) in [(0x2801, filter), (0x2800, filter), (0x2802, 0x812f), (0x2803, 0x812f)] {
            (gl.glTexParameteri)(TEX, k, v);
        }
        (gl.glTexImage2D)(TEX, 0, RGBA as c_int, w as c_int, h as c_int, 0, RGBA, BYTE, null());
    }

    unsafe fn draw(&self, p: &Program, texture: c_uint, scale: [f32; 4]) {
        (self.gl.glUseProgram)(p.id);
        (self.gl.glUniform4f)(p.scale, scale[0], scale[1], scale[2], scale[3]);
        (self.gl.glBindTexture)(TEX, texture);
        (self.gl.glDrawArrays)(5, 0, 4);
    }

    /// A new raw frame becomes the picture; `present` shows it.
    pub fn picture(&mut self, m: &'static Mode, raw: &[u8], b: Balance, boost: f32) -> Result<(), String> {
        let (tw, hw, hh) = (m.stride() / 4, m.pw() / 2, m.h / 2);
        assert!(raw.len() >= m.bytes());
        unsafe {
            if !self.mode.is_some_and(|o| std::ptr::eq(o, m)) {
                for t in self.raws {
                    self.texture(t, tw, m.h, NEAREST);
                }
                self.texture(self.picture, hw, hh, LINEAR);
                (self.gl.glBindFramebuffer)(FB, self.fb);
                (self.gl.glFramebufferTexture2D)(FB, 0x8ce0, TEX, self.picture, 0);
                if (self.gl.glCheckFramebufferStatus)(FB) != 0x8cd5 {
                    return Err("the GPU does not draw to a texture".into());
                }
                self.mode = Some(m);
            }
            let gl = &self.gl;
            let t = self.raws[self.next];
            self.next = (self.next + 1) % self.raws.len();
            (gl.glBindTexture)(TEX, t);
            (gl.glTexSubImage2D)(TEX, 0, 0, 0, tw as c_int, m.h as c_int, RGBA, BYTE, raw.as_ptr().cast());
            (gl.glBindFramebuffer)(FB, self.fb);
            (gl.glViewport)(0, 0, hw as c_int, hh as c_int);
            (gl.glUseProgram)(self.develop.id);
            let at = |n: &CStr| (gl.glGetUniformLocation)(self.develop.id, n.as_ptr());
            let g = boost / (WHITE - m.black) as f32;
            (gl.glUniform2f)(at(c"size"), tw as f32, m.h as f32);
            (gl.glUniform1f)(at(c"black"), m.black as f32);
            (gl.glUniform3f)(at(c"gain"), b.r * g, g, b.b * g);
            self.draw(&self.develop, t, [hw as f32, hh as f32, 0.0, 0.0]);
        }
        Ok(())
    }

    /// Lines `y` to `y + h` of the canvas have changed.
    pub fn canvas(&self, px: &[u32], y: usize, h: usize) {
        let rows = &px[y * W..][..h * W];
        unsafe {
            (self.gl.glBindTexture)(TEX, self.canvas);
            (self.gl.glTexSubImage2D)(TEX, 0, 0, y as c_int, W as c_int, h as c_int, RGBA, BYTE, rows.as_ptr().cast());
        }
    }

    /// The picture and the canvas over it to the window.
    pub fn present(&self) -> Result<(), String> {
        let gl = &self.gl;
        unsafe {
            (gl.glBindFramebuffer)(FB, 0);
            (gl.glViewport)(0, 0, W as c_int, H as c_int);
            (gl.glClearColor)(0.0, 0.0, 0.0, 1.0);
            (gl.glClear)(0x4000);
            if let Some(m) = self.mode {
                (gl.glViewport)(0, (H - VIEW_H) as c_int, W as c_int, VIEW_H as c_int);
                // the front camera as a mirror; the first line is at the top
                let s = if m.name == "front" { [-1.0, -1.0, 1.0, 1.0] } else { [1.0, -1.0, 0.0, 1.0] };
                self.draw(&self.copy, self.picture, s);
                (gl.glViewport)(0, 0, W as c_int, H as c_int);
            }
            (gl.glEnable)(BLEND);
            self.draw(&self.layer, self.canvas, [1.0, -1.0, 0.0, 1.0]);
            (gl.glDisable)(BLEND);
            let e = (gl.glGetError)();
            if e != 0 || (self.egl.eglSwapBuffers)(self.display, self.surface) == 0 {
                return Err(format!("the GPU stopped drawing ({e:#x})"));
            }
        }
        Ok(())
    }
}

impl Drop for Screen {
    fn drop(&mut self) {
        unsafe {
            (self.egl.eglMakeCurrent)(self.display, null_mut(), null_mut(), null_mut());
            (self.egl.eglDestroySurface)(self.display, self.surface);
            (self.wl_egl.wl_egl_window_destroy)(self.window);
            (self.egl.eglTerminate)(self.display);
        }
    }
}

unsafe fn program(gl: &Gl, fragment: &str) -> Result<Program, ()> {
    let id = (gl.glCreateProgram)();
    for (kind, text) in [(0x8b31, VERTEX), (0x8b30, fragment)] {
        let s = (gl.glCreateShader)(kind);
        (gl.glShaderSource)(s, 1, &text.as_ptr().cast(), &(text.len() as c_int));
        (gl.glCompileShader)(s);
        (gl.glAttachShader)(id, s);
    }
    (gl.glBindAttribLocation)(id, 0, c"at".as_ptr());
    (gl.glLinkProgram)(id);
    let mut ok = 0;
    (gl.glGetProgramiv)(id, 0x8b82, &mut ok);
    if ok == 0 { Err(()) } else { Ok(Program { id, scale: (gl.glGetUniformLocation)(id, c"scale".as_ptr()) }) }
}
