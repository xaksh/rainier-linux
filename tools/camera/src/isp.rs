// SPDX-License-Identifier: MIT
//! From raw frames to pictures. Both sensors: green red / blue green, 10 bits.

use crate::cam::Mode;
use std::sync::OnceLock;

pub const WHITE: i32 = 1023;

/// White balance: red and blue against green.
#[derive(Clone, Copy)]
pub struct Balance {
    pub r: f32,
    pub b: f32,
}

impl Default for Balance {
    fn default() -> Self {
        Balance { r: 1.4, b: 1.3 }
    }
}

/// Six 10-bit pixels in 64 bits, little endian. Only the lines that `want` names.
pub fn unpack(m: &Mode, raw: &[u8], px: &mut Vec<u16>, want: impl Fn(usize) -> bool) {
    px.resize(m.w * m.h, 0);
    for (y, (line, out)) in raw.chunks_exact(m.stride()).zip(px.chunks_exact_mut(m.w)).enumerate() {
        if !want(y) {
            continue;
        }
        for (b, o) in line.chunks_exact(8).zip(out.chunks_mut(6)) {
            let lo = u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
            let hi = u32::from_le_bytes([b[4], b[5], b[6], b[7]]);
            let six = [lo, lo >> 10, lo >> 20, lo >> 30 | hi << 2, hi >> 8, hi >> 18].map(|v| (v & 1023) as u16);
            if let Ok(o) = <&mut [u16; 6]>::try_from(&mut *o) {
                *o = six;
            } else {
                let n = o.len();
                o.copy_from_slice(&six[..n]);
            }
        }
    }
}

pub struct Light {
    /// mean of green above black; the middle counts twice
    pub mean: f32,
    /// the level that 1% of the picture is above
    pub high: i32,
}

pub fn light(m: &Mode, px: &[u16]) -> Light {
    let mut hist = [0u32; 1024];
    let (mut n, mut sum) = (0u32, 0u64);
    for y in (0..m.h).step_by(8) {
        let row = &px[y * m.w..][..m.pw()];
        let mid = y > m.h / 4 && y < m.h * 3 / 4;
        for x in (0..row.len()).step_by(8) {
            let w = 1 + (mid && x > m.w / 4 && x < m.w * 3 / 4) as u32;
            let v = row[x] & 1023;
            hist[v as usize] += w;
            n += w;
            sum += (w * (v as i32 - m.black).max(0) as u32) as u64;
        }
    }
    let (mut high, mut above) = (WHITE, 0);
    while high > 0 && above < n / 100 {
        above += hist[high as usize];
        high -= 1;
    }
    Light { mean: sum as f32 / n as f32, high }
}

/// Grey world, without clipped, dark and strongly coloured spots.
pub fn balance(m: &Mode, px: &[u16]) -> Option<Balance> {
    let (mut r, mut g, mut b, mut n) = (0i64, 0i64, 0i64, 0);
    for y in (0..m.h - 1).step_by(8) {
        for x in (0..m.pw() - 1).step_by(8) {
            let i = y * m.w + x;
            let (g0, r0, b0, g1) = (px[i] as i32, px[i + 1] as i32, px[i + m.w] as i32, px[i + m.w + 1] as i32);
            let (gg, rr, bb) = ((g0 + g1) / 2 - m.black, r0 - m.black, b0 - m.black);
            if g0 > 950 || r0 > 950 || b0 > 950 || gg < 16 {
                continue;
            }
            if 10 * rr > 22 * gg || 10 * bb > 22 * gg || gg > 3 * rr || gg > 3 * bb {
                continue;
            }
            r += rr as i64;
            g += gg as i64;
            b += bb as i64;
            n += 1;
        }
    }
    (n > 200).then(|| Balance {
        r: (g as f32 / r.max(1) as f32).clamp(0.8, 3.0),
        b: (g as f32 / b.max(1) as f32).clamp(0.8, 3.0),
    })
}

/// Contrast around a spot: the strongest hundredth of the edges in green.
pub fn sharpness(m: &Mode, px: &[u16], at: (f32, f32)) -> f32 {
    let (hw, hh) = (m.pw() / 6, m.h / 6);
    let cx = ((at.0 * m.pw() as f32) as usize).clamp(hw + 8, m.pw() - hw - 8);
    let cy = ((at.1 * m.h as f32) as usize).clamp(hh + 8, m.h - hh - 8);
    let mut hist = [0u32; 4096];
    let mut n = 0;
    // a cross of five greens, against the noise
    let cross = |x: usize, y: usize| {
        let i = y * m.w + x;
        px[i] as i32 + px[i - 2] as i32 + px[i + 2] as i32 + px[i - 2 * m.w] as i32 + px[i + 2 * m.w] as i32
    };
    for y in ((cy - hh) & !1..cy + hh).step_by(4) {
        for x in ((cx - hw) & !1..cx + hw).step_by(2) {
            let e = (cross(x - 4, y) + cross(x + 4, y) - 2 * cross(x, y)).unsigned_abs();
            hist[(e as usize / 4).min(4095)] += 1;
            n += 1;
        }
    }
    let (mut left, mut sum) = (n / 100, 0u64);
    for (v, &c) in hist.iter().enumerate().rev() {
        let c = c.min(left);
        sum += c as u64 * v as u64;
        left -= c;
        if left == 0 {
            break;
        }
    }
    sum as f32 / (n / 100) as f32
}

/// Linear 0..4095 to 8 bits: sRGB with a little contrast.
fn curve() -> &'static [u8; 4096] {
    static C: OnceLock<[u8; 4096]> = OnceLock::new();
    C.get_or_init(|| {
        std::array::from_fn(|i| {
            let v = i as f32 / 4095.0;
            let v = if v <= 0.0031308 { 12.92 * v } else { 1.055 * v.powf(1.0 / 2.4) - 0.055 };
            let v = v + 0.12 * (v * v * (3.0 - 2.0 * v) - v);
            (255.0 * v + 0.5) as u8
        })
    })
}

/// White balance and colour in fixed point, black already taken off.
struct Colour {
    r: i32,
    g: i32,
    b: i32,
    curve: &'static [u8; 4096],
}

impl Colour {
    fn new(m: &Mode, b: Balance, boost: f32) -> Colour {
        let f = boost * 4095.0 / (WHITE - m.black) as f32 * 256.0;
        Colour { r: (b.r * f) as i32, g: f as i32, b: (b.b * f) as i32, curve: curve() }
    }

    #[inline(always)]
    fn rgb(&self, r: i32, g: i32, b: i32) -> [u8; 3] {
        let (r, g, b) = ((r * self.r) >> 8, (g * self.g) >> 8, (b * self.b) >> 8);
        // the sensors' filters are pale: more colour, same brightness
        let l = (r * 5 + g * 9 + b * 2) >> 4;
        [r, g, b].map(|c| self.curve[(l + (((c - l) * 3) >> 1)).clamp(0, 4095) as usize])
    }
}

#[inline(always)]
fn mix(a: u32, b: u32, f: u32) -> u32 {
    let rb = ((a & 0xff00ff) * (256 - f) + (b & 0xff00ff) * f) >> 8 & 0xff00ff;
    let g = ((a & 0xff00) * (256 - f) + (b & 0xff00) * f) >> 8 & 0xff00;
    rb | g
}

/// Scales 0x00RRGGBB pictures, linear in both directions.
pub struct Scaler {
    sw: usize,
    sh: usize,
    dw: usize,
    dh: usize,
    xs: Vec<(u32, u32)>,
    rows: [Vec<u32>; 2],
}

impl Scaler {
    pub fn new(sw: usize, sh: usize, dw: usize, dh: usize, mirror: bool) -> Scaler {
        let xs = (0..dw)
            .map(|x| {
                let x = if mirror { dw - 1 - x } else { x };
                let p = (x * (sw - 1) * 256 / dw.max(2)) as u32;
                (p >> 8, p & 255)
            })
            .collect();
        Scaler { sw, sh, dw, dh, xs, rows: [vec![0; dw], vec![0; dw]] }
    }

    /// `line` fills one line of the source.
    pub fn run(&mut self, out: &mut [u32], mut line: impl FnMut(usize, &mut [u32])) {
        let mut src = vec![0u32; self.sw];
        let mut have = [usize::MAX; 2];
        for (y, out) in out.chunks_exact_mut(self.dw).take(self.dh).enumerate() {
            let p = y * (self.sh - 1) * 256 / self.dh;
            let (y0, f) = (p >> 8, (p & 255) as u32);
            for want in [y0, y0 + 1] {
                let slot = want & 1;
                if have[slot] != want {
                    line(want, &mut src);
                    for (d, &(x, f)) in self.rows[slot].iter_mut().zip(&self.xs) {
                        let x = x as usize;
                        *d = mix(src[x], src[x + 1], f);
                    }
                    have[slot] = want;
                }
            }
            let (a, b) = (&self.rows[y0 & 1], &self.rows[(y0 + 1) & 1]);
            for ((o, &a), &b) in out.iter_mut().zip(a).zip(b) {
                *o = mix(a, b, f);
            }
        }
    }
}

/// The preview: every 2x2 group of the sensor is one pixel, scaled to the screen.
pub struct Preview {
    mode: *const Mode,
    scaler: Scaler,
}

// the pointer is only compared
unsafe impl Send for Preview {}

impl Preview {
    pub fn new(m: &'static Mode, dw: usize, dh: usize) -> Preview {
        // the front camera as a mirror
        Preview { mode: m, scaler: Scaler::new(m.pw() / 2, m.h / 2, dw, dh, m.name == "front") }
    }

    pub fn is_for(&self, m: &'static Mode) -> bool {
        std::ptr::eq(self.mode, m)
    }

    pub fn run(&mut self, m: &Mode, px: &[u16], b: Balance, boost: f32, out: &mut [u32]) {
        let c = Colour::new(m, b, boost);
        self.scaler.run(out, |y, line| {
            let (gr, bg) = px[2 * y * m.w..][..2 * m.w].split_at(m.w);
            for ((o, gr), bg) in line.iter_mut().zip(gr.chunks_exact(2)).zip(bg.chunks_exact(2)) {
                let g = ((gr[0] as i32 + bg[1] as i32) >> 1) - m.black;
                let [r, g, b] = c.rgb(gr[1] as i32 - m.black, g, bg[0] as i32 - m.black);
                *o = (r as u32) << 16 | (g as u32) << 8 | b as u32;
            }
        });
    }
}

/// The photo: full size, with the 5x5 linear filters of Malvar, He and Cutler.
pub fn develop(m: &Mode, raw: &[u8], bal: Balance) -> (usize, usize, Vec<u8>) {
    let (w, h) = (m.pw(), m.h);
    let mut px = vec![];
    unpack(m, raw, &mut px, |_| true);
    let c = Colour::new(m, bal, 1.0);
    let mut out = vec![0u8; w * h * 3];
    let threads = std::thread::available_parallelism().map_or(1, |n| n.get());
    let part = h.div_ceil(threads);
    std::thread::scope(|s| {
        for (t, out) in out.chunks_mut(part * w * 3).enumerate() {
            let (px, c) = (&px, &c);
            s.spawn(move || {
                // keep the phone quick meanwhile; per thread on Linux
                unsafe { libc::setpriority(libc::PRIO_PROCESS, 0, 10) };
                for (i, out) in out.chunks_exact_mut(w * 3).enumerate() {
                    develop_line(m, px, t * part + i, c, out);
                }
            });
        }
    });
    (w, h, out)
}

fn develop_line(m: &Mode, px: &[u16], y: usize, c: &Colour, out: &mut [u8]) {
    let (w, h) = (m.pw(), m.h);
    let fold = |v: isize, n: usize| -> usize {
        let n = n as isize;
        (if v < 0 { -v } else if v >= n { 2 * n - 2 - v } else { v }) as usize
    };
    let rows: [&[u16]; 5] = std::array::from_fn(|i| &px[fold(y as isize + i as isize - 2, h) * m.w..][..w]);
    for (x, o) in out.chunks_exact_mut(3).enumerate() {
        let xs: [usize; 5] = if x >= 2 && x + 2 < w {
            [x - 2, x - 1, x, x + 1, x + 2]
        } else {
            std::array::from_fn(|i| fold(x as isize + i as isize - 2, w))
        };
        let p = |dx: usize, dy: usize| rows[dy][xs[dx]] as i32 - m.black;
        let v = p(2, 2);
        let (n1, e1) = (p(2, 1) + p(2, 3), p(1, 2) + p(3, 2));
        let (n2, e2) = (p(2, 0) + p(2, 4), p(0, 2) + p(4, 2));
        let d = p(1, 1) + p(3, 1) + p(1, 3) + p(3, 3);
        let (r, g, b);
        if (x ^ y) & 1 == 1 {
            // red or blue here
            let far = (12 * v + 4 * d - 3 * (n2 + e2)) >> 4;
            g = (4 * v + 2 * (n1 + e1) - n2 - e2) >> 3;
            (r, b) = if y & 1 == 1 { (far, v) } else { (v, far) };
        } else {
            let hor = (10 * v + 8 * e1 - 2 * d - 2 * e2 + n2) >> 4;
            let ver = (10 * v + 8 * n1 - 2 * d - 2 * n2 + e2) >> 4;
            g = v;
            (r, b) = if y & 1 == 1 { (ver, hor) } else { (hor, ver) };
        }
        o.copy_from_slice(&c.rgb(r, g, b));
    }
}
