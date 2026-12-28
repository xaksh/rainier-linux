// SPDX-License-Identifier: MIT
//! The rainier_cam kernel module's live stream, and the automatic exposure,
//! white balance and focus on top of it.

use crate::isp::{self, Balance};
use std::fs::{File, OpenOptions};
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::process::Command;

const DIR: &str = "/sys/kernel/debug/rainier_cam";

/// A camera and size, as the kernel module names them.
pub struct Mode {
    pub name: &'static str,
    pub w: usize,
    pub h: usize,
    /// columns at the right that are not picture
    pub crop: usize,
    /// black level, measured with one line of exposure
    pub black: i32,
    pub line_us: f32,
    /// in 1/256
    pub gain_min: f32,
    pub gain_max: f32,
}

pub static FRONT: Mode = Mode { name: "front", w: 1612, h: 1208, crop: 0, black: 42, line_us: 24.8, gain_min: 368.0, gain_max: 3680.0 };
pub static REAR_HALF: Mode = Mode { name: "rear-half", w: 1312, h: 976, crop: 12, black: 66, line_us: 16.85, gain_min: 256.0, gain_max: 4096.0 };
pub static REAR: Mode = Mode { name: "rear", w: 2608, h: 1952, crop: 8, black: 66, line_us: 16.85, gain_min: 256.0, gain_max: 4096.0 };

impl Mode {
    pub fn stride(&self) -> usize {
        self.w.div_ceil(6) * 8 / 16 * 16 + if self.w.div_ceil(6) * 8 % 16 != 0 { 16 } else { 0 }
    }
    pub fn bytes(&self) -> usize {
        self.stride() * self.h
    }
    /// Picture columns.
    pub fn pw(&self) -> usize {
        self.w - self.crop
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Exposure {
    pub lines: u32,
    pub gain: u32,
}

impl Exposure {
    pub fn seconds(&self, m: &Mode) -> f32 {
        self.lines as f32 * m.line_us / 1e6
    }
    /// Microseconds at gain 1.
    fn light(&self, m: &Mode) -> f32 {
        self.lines as f32 * m.line_us * self.gain as f32 / 256.0
    }
}

/// Whole periods of the lamps' flicker (100 Hz), or stripes appear.
fn no_flicker(us: f32) -> f32 {
    if us > 10_000.0 { (us / 10_000.0).floor() * 10_000.0 } else { us }
}

fn with_time(m: &Mode, light: f32, us: f32) -> Exposure {
    let lines = (no_flicker(us) / m.line_us).round().max(1.0);
    let gain = (light / (lines * m.line_us) * 256.0).clamp(m.gain_min, m.gain_max);
    Exposure { lines: lines as u32, gain: gain as u32 }
}

/// For the preview: smooth motion first, so gain before time, and never above 1/20 s.
fn split_preview(m: &Mode, light: f32) -> Exposure {
    let (at_min, at_max) = (light * 256.0 / m.gain_min, light * 256.0 / m.gain_max);
    with_time(m, light, if at_min <= 30_000.0 { at_min } else { at_max.clamp(30_000.0, 50_000.0) })
}

/// For a photo: little noise first, so time up to 1/20 s, gain to 4, time to 1/8 s, gain.
fn split_photo(m: &Mode, light: f32) -> Exposure {
    let at_min = light * 256.0 / m.gain_min;
    with_time(m, light, if at_min <= 50_000.0 { at_min } else { (light / 4.0).clamp(50_000.0, 120_000.0) })
}

/// A finished shot, still raw.
pub struct Shot {
    pub mode: &'static Mode,
    pub raw: Vec<u8>,
    pub balance: Balance,
    pub exposure: Exposure,
}

pub struct Camera {
    live: File,
    /// the GPU draws from `raw`; `px` is then unpacked only where it is measured
    gpu: bool,
    pub mode: &'static Mode,
    pub raw: Vec<u8>,
    /// the newest frame, one sample per pixel
    pub px: Vec<u16>,
    pub exposure: Exposure,
    /// microseconds at gain 1 that the scene needs; more than `exposure` gives in the dark
    light: f32,
    /// frames until the last change of exposure or focus shows
    wait: u32,
    /// what the user asked for, in stops
    pub bias: f32,
    pub balance: Balance,
    balance_known: bool,
    pub settled: bool,
    pub focus: i32,
    sharp_ref: f32,
    changed: u32,
}

fn other(s: impl Into<String>) -> Error {
    Error::new(ErrorKind::Other, s.into())
}

fn report() -> String {
    std::fs::read_to_string(format!("{DIR}/report")).unwrap_or_default()
}

impl Camera {
    pub fn open(front: bool, gpu: bool) -> Result<Camera> {
        if !Path::new("/sys/kernel/debug/clk").exists() {
            let _ = Command::new("mount").args(["-t", "debugfs", "debugfs", "/sys/kernel/debug"]).status();
        }
        let path = format!("{DIR}/live");
        if !Path::new(&path).exists() {
            let _ = Command::new("modprobe").arg("rainier_cam").status();
        }
        let live = OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC).open(&path).map_err(|e| {
            match e.kind() {
                ErrorKind::NotFound => other("the camera driver (rainier_cam) is not there"),
                ErrorKind::ResourceBusy => other("the camera is in use"),
                _ => e,
            }
        })?;
        let mode = if front { &FRONT } else { &REAR_HALF };
        let mut c = Camera {
            live,
            gpu,
            mode,
            raw: vec![],
            px: vec![],
            exposure: split_preview(mode, 60_000.0),
            light: 60_000.0,
            wait: 0,
            bias: 0.0,
            balance: Balance::default(),
            balance_known: false,
            settled: false,
            focus: 300,
            sharp_ref: 0.0,
            changed: 0,
        };
        c.start(mode)?;
        Ok(c)
    }

    fn command(&mut self, cmd: &str) -> Result<()> {
        self.live.write_all(cmd.as_bytes()).map_err(|e| other(format!("{cmd}: {e}\n{}", report())))
    }

    fn focus_arg(&self, m: &Mode) -> String {
        if m.name == "front" { String::new() } else { format!(" {}", self.focus) }
    }

    fn start(&mut self, m: &'static Mode) -> Result<()> {
        let e = self.exposure;
        self.command(&format!("start {} {} {}{}", m.name, e.lines, e.gain, self.focus_arg(m)))?;
        self.mode = m;
        self.raw.resize(m.bytes(), 0);
        self.wait = 0;
        Ok(())
    }

    fn set(&mut self) -> Result<()> {
        let e = self.exposure;
        self.wait = 2;
        self.command(&format!("set {} {}{}", e.lines, e.gain, self.focus_arg(self.mode)))
    }

    /// How much brighter the preview must be drawn than it was exposed.
    pub fn boost(&self) -> f32 {
        (self.light / self.exposure.light(self.mode)).clamp(1.0, 4.0)
    }

    pub fn is_front(&self) -> bool {
        self.mode.name == "front"
    }

    pub fn switch(&mut self, front: bool) -> Result<()> {
        let m = if front { &FRONT } else { &REAR_HALF };
        self.exposure = split_preview(m, self.light);
        self.settled = false;
        self.balance_known = false;
        self.sharp_ref = 0.0;
        self.start(m)
    }

    fn read(&mut self) -> Result<()> {
        let n = self.live.read(&mut self.raw).map_err(|e| other(format!("no picture from the camera: {e}")))?;
        if n != self.raw.len() {
            return Err(other("the frame is too short"));
        }
        Ok(())
    }

    /// The next frame, unpacked; exposure and white balance follow it.
    pub fn frame(&mut self) -> Result<()> {
        self.read()?;
        if self.wait > 0 {
            self.wait -= 1;
            if !self.gpu {
                isp::unpack(self.mode, &self.raw, &mut self.px, |_| true);
            }
            return Ok(());
        }
        let (gpu, h) = (self.gpu, self.mode.h);
        // `light` and `balance`; the even lines in the middle are for `sharpness`
        let measured = |y: usize| y % 8 < 2 || y % 2 == 0 && y.abs_diff(h / 2) <= h / 6 + 4;
        isp::unpack(self.mode, &self.raw, &mut self.px, |y| !gpu || measured(y));
        self.expose()?;
        if let Some(b) = isp::balance(self.mode, &self.px) {
            let k = if self.balance_known { 0.1 } else { 1.0 };
            self.balance.r += (b.r - self.balance.r) * k;
            self.balance.b += (b.b - self.balance.b) * k;
            self.balance_known = true;
        }
        Ok(())
    }

    /// Frames until the brightness is right, 2 seconds at most.
    pub fn settle(&mut self, mut tick: impl FnMut(&Camera)) -> Result<()> {
        for _ in 0..40 {
            if self.settled && self.wait == 0 {
                break;
            }
            self.frame()?;
            tick(self);
        }
        Ok(())
    }

    fn expose(&mut self) -> Result<()> {
        let m = self.mode;
        let l = isp::light(m, &self.px);
        let bias = self.bias.exp2();
        let white = (isp::WHITE - m.black) as f32;
        let mut k = 190.0 * bias / l.mean.max(1.0);
        // keep the highlights
        if l.high >= 1000 {
            k = k.min(if l.mean > 120.0 * bias { 0.6 } else { 1.0 });
        } else {
            k = k.min(1.3 * bias.max(1.0) * white / ((l.high - m.black) as f32).max(1.0));
        }
        let k = k.clamp(1.0 / 16.0, 16.0);
        let light = (self.exposure.light(m) * k).min(120_000.0 * m.gain_max / 256.0);
        if (0.87..1.15).contains(&(light / self.light)) {
            self.settled = true;
            return Ok(());
        }
        self.light = light;
        self.settled = false;
        let e = split_preview(m, light);
        if e == self.exposure {
            return Ok(());
        }
        self.exposure = e;
        self.set()
    }

    /// Focus on a spot (0 to 1 across the picture). `tick` gets every frame on the way.
    /// False: nothing there to focus on.
    pub fn autofocus(&mut self, at: (f32, f32), tick: &mut dyn FnMut(&Camera)) -> Result<bool> {
        if self.is_front() {
            return Ok(true);
        }
        // the lens starts to move at about 250
        let coarse = [260, 310, 360, 410, 460, 520, 590, 670];
        let mut v = [0f32; 8];
        for (i, &p) in coarse.iter().enumerate() {
            v[i] = self.sharpness_at(p, at, tick)?;
        }
        let k = (0..v.len()).max_by(|&a, &b| v[a].total_cmp(&v[b])).unwrap();
        let low = v.iter().copied().fold(f32::INFINITY, f32::min);
        let mut best = (v[k], coarse[k]);
        let found = v[k] > 1.12 * low;
        if found {
            let left = if k > 0 { (coarse[k - 1] + coarse[k]) / 2 } else { coarse[k] };
            let right = if k + 1 < v.len() { (coarse[k + 1] + coarse[k]) / 2 } else { coarse[k] };
            for p in [left, right] {
                if p != coarse[k] {
                    let s = self.sharpness_at(p, at, tick)?;
                    if s > best.0 {
                        best = (s, p);
                    }
                }
            }
        } else {
            best = (v[1], 300);
        }
        if std::env::var_os("CAMERA_DEBUG").is_some() {
            eprintln!("focus: {coarse:?} {v:.0?} -> {best:?} {}", if found { "" } else { "(flat)" });
        }
        self.focus = best.1;
        self.set()?;
        self.sharp_ref = 0.0;
        self.changed = 0;
        Ok(found)
    }

    fn sharpness_at(&mut self, pos: i32, at: (f32, f32), tick: &mut dyn FnMut(&Camera)) -> Result<f32> {
        self.focus = pos;
        self.set()?;
        self.wait = 0;
        for i in 0..3 {
            self.read()?;
            if i != 1 {
                isp::unpack(self.mode, &self.raw, &mut self.px, |_| true);
                tick(self);
            }
        }
        Ok(isp::sharpness(self.mode, &self.px, at))
    }

    /// Has the scene changed so much since the last focusing that it needs another?
    pub fn wants_focus(&mut self) -> bool {
        if self.is_front() || !self.settled || self.wait > 0 {
            return false;
        }
        let s = isp::sharpness(self.mode, &self.px, (0.5, 0.5)) / isp::light(self.mode, &self.px).mean.max(4.0);
        if self.sharp_ref == 0.0 {
            self.sharp_ref = s;
        }
        let r = s / self.sharp_ref;
        self.changed = if !(0.6..1.7).contains(&r) { self.changed + 1 } else { 0 };
        if self.changed == 21 && std::env::var_os("CAMERA_DEBUG").is_some() {
            eprintln!("focus: scene changed, {s:.2} was {:.2}", self.sharp_ref);
        }
        self.changed > 20
    }

    /// Take a photo at full size and go back to the preview.
    pub fn shoot(&mut self) -> Result<Shot> {
        let preview = self.exposure;
        let half = self.mode;
        let full: &'static Mode = if self.is_front() { &FRONT } else { &REAR };
        self.exposure = split_photo(full, self.light);
        let exposure = self.exposure;
        let res = self.start(full).and_then(|_| self.read());
        let raw = std::mem::take(&mut self.raw);
        self.exposure = preview;
        self.start(half)?;
        res?;
        Ok(Shot { mode: full, raw, balance: self.balance, exposure })
    }
}
