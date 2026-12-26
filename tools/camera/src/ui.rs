// SPDX-License-Identifier: MIT
//! The app: X11 window with shared memory, buttons and keys. One thread runs the
//! camera, one draws, and each photo is developed in one of its own.

use crate::cam::Camera;
use crate::isp::Preview;
use crate::save::{self, Photo};
use fontdue::{Font, FontSettings};
use std::error::Error;
use std::path::Path;
use std::sync::mpsc::{channel, sync_channel, Receiver, RecvTimeoutError, Sender, SyncSender, TryRecvError};
use std::time::{Duration, Instant};
use x11rb::connection::Connection;
use x11rb::protocol::shm::ConnectionExt as _;
use x11rb::protocol::xproto::*;
use x11rb::protocol::Event;
use x11rb::rust_connection::RustConnection;
use x11rb::wrapper::ConnectionExt as _;

pub const W: usize = 720;
const H: usize = 720;
/// The picture is 4:3 at the top, the buttons are below it.
pub const VIEW_H: usize = 540;

const BUTTON_Y: i32 = 630;
const SHUTTER: (i32, i32) = (360, 52); // x, radius
const SWITCH: (i32, i32) = (110, 38);
const LAST: (usize, usize, usize, usize) = (556, 584, 124, 93);

const BG: u32 = 0x0d1117;
const FG: u32 = 0xe6edf3;
const DIM: u32 = 0x30363d;
const GOOD: u32 = 0x56d364;
const WARN: u32 = 0xe3b341;

/// The power key's daemon puts this here while the phone sleeps.
const ASLEEP: &str = "/run/q5-asleep";

/* ---- drawing ------------------------------------------------------------- */

struct Canvas {
    px: &'static mut [u32],
    font: Option<Font>,
}

fn blend(a: u32, b: u32, f: f32) -> u32 {
    let f = (f.clamp(0.0, 1.0) * 256.0) as u32;
    let c = |s: u32| ((a >> s & 255) * (256 - f) + (b >> s & 255) * f) >> 8 << s;
    c(16) | c(8) | c(0)
}

impl Canvas {
    fn rect(&mut self, x: usize, y: usize, w: usize, h: usize, c: u32) {
        for row in self.px.chunks_exact_mut(W).skip(y).take(h) {
            row[x..(x + w).min(W)].fill(c);
        }
    }

    fn frame(&mut self, x: i32, y: i32, w: i32, h: i32, c: u32) {
        let (x0, y0) = (x.clamp(0, W as i32 - 3) as usize, y.clamp(0, H as i32 - 3) as usize);
        let (w, h) = ((w as usize).min(W - x0), (h as usize).min(H - y0));
        self.rect(x0, y0, w, 3, c);
        self.rect(x0, y0 + h - 3, w, 3, c);
        self.rect(x0, y0, 3, h, c);
        self.rect(x0 + w - 3, y0, 3, h, c);
    }

    /// From radius `r0` to `r1`.
    fn ring(&mut self, cx: i32, cy: i32, r0: f32, r1: f32, c: u32) {
        let r = r1 as i32 + 1;
        for y in (cy - r).max(0)..(cy + r + 1).min(H as i32) {
            for x in (cx - r).max(0)..(cx + r + 1).min(W as i32) {
                let d = (((x - cx).pow(2) + (y - cy).pow(2)) as f32).sqrt();
                let a = (r1 - d + 0.5).min(d - r0 + 0.5);
                if a > 0.0 {
                    let p = &mut self.px[y as usize * W + x as usize];
                    *p = blend(*p, c, a);
                }
            }
        }
    }

    fn width(&self, s: &str, size: f32) -> usize {
        self.font.as_ref().map_or(0, |f| s.chars().map(|c| f.metrics(c, size).advance_width).sum::<f32>() as usize)
    }

    fn text(&mut self, x: usize, base: usize, s: &str, size: f32, c: u32) {
        let Some(font) = &self.font else { return };
        let mut pen = x as f32;
        for ch in s.chars() {
            let (m, cover) = font.rasterize(ch, size);
            for (i, &a) in cover.iter().enumerate() {
                let px = pen as i32 + m.xmin + (i % m.width) as i32;
                let py = base as i32 - m.ymin - m.height as i32 + (i / m.width) as i32;
                if a > 0 && (0..W as i32).contains(&px) && (0..H as i32).contains(&py) {
                    let p = &mut self.px[py as usize * W + px as usize];
                    *p = blend(*p, c, a as f32 / 255.0);
                }
            }
            pen += m.advance_width;
        }
    }

    /// A photo (W x VIEW_H) made smaller.
    fn thumbnail(&mut self, (x0, y0, w, h): (usize, usize, usize, usize), src: &[u32]) {
        for y in 0..h {
            for x in 0..w {
                let (sx, sy) = (x * W / w, y * VIEW_H / h);
                let mut s = [0u32; 3];
                for dy in 0..4 {
                    for dx in 0..4 {
                        let p = src[(sy + dy).min(VIEW_H - 1) * W + (sx + dx).min(W - 1)];
                        s[0] += p >> 16 & 255;
                        s[1] += p >> 8 & 255;
                        s[2] += p & 255;
                    }
                }
                self.px[(y0 + y) * W + x0 + x] = s[0] / 16 << 16 | s[1] / 16 << 8 | s[2] / 16;
            }
        }
    }
}

fn load_font() -> Option<Font> {
    ["jetbrains-mono/JetBrainsMono-Regular.ttf", "dejavu/DejaVuSansMono.ttf", "dejavu/DejaVuSans.ttf"]
        .iter()
        .filter_map(|f| std::fs::read(Path::new("/usr/share/fonts/truetype").join(f)).ok())
        .find_map(|d| Font::from_bytes(d, FontSettings::default()).ok())
}

/* ---- window -------------------------------------------------------------- */

struct Window {
    x: RustConnection,
    win: u32,
    gc: u32,
    seg: u32,
    depth: u8,
    /// keysyms of each keycode, from `key_min` on
    keys: Vec<Vec<u32>>,
    key_min: usize,
    canvas: Canvas,
}

impl Window {
    fn open(title: &str) -> Result<Window, Box<dyn Error>> {
        let (x, n) = x11rb::connect(None).map_err(|e| format!("no screen ({e}); start it from the desktop"))?;
        let s = x.setup().roots[n].clone();
        let (win, gc, seg) = (x.generate_id()?, x.generate_id()?, x.generate_id()?);
        let events = EventMask::KEY_PRESS | EventMask::BUTTON_PRESS | EventMask::EXPOSURE;
        let aux = CreateWindowAux::new().background_pixel(BG).event_mask(events);
        x.create_window(s.root_depth, win, s.root, 0, 0, W as u16, H as u16, 0, WindowClass::INPUT_OUTPUT, 0, &aux)?;
        x.create_gc(gc, win, &CreateGCAux::new().graphics_exposures(0))?;
        let atom = |name: &str| -> Result<u32, Box<dyn Error>> { Ok(x.intern_atom(false, name.as_bytes())?.reply()?.atom) };
        x.change_property8(PropMode::REPLACE, win, AtomEnum::WM_NAME, AtomEnum::STRING, title.as_bytes())?;
        x.change_property8(PropMode::REPLACE, win, AtomEnum::WM_CLASS, AtomEnum::STRING, b"camera\0Camera\0")?;
        let full = atom("_NET_WM_STATE_FULLSCREEN")?;
        x.change_property32(PropMode::REPLACE, win, atom("_NET_WM_STATE")?, AtomEnum::ATOM, &[full])?;
        let del = atom("WM_DELETE_WINDOW")?;
        x.change_property32(PropMode::REPLACE, win, atom("WM_PROTOCOLS")?, AtomEnum::ATOM, &[del])?;

        x.shm_query_version()?.reply()?;
        let px = unsafe {
            let id = libc::shmget(libc::IPC_PRIVATE, W * H * 4, libc::IPC_CREAT | 0o600);
            let p = if id < 0 { usize::MAX as *mut libc::c_void } else { libc::shmat(id, std::ptr::null(), 0) };
            if p as usize == usize::MAX {
                return Err("no shared memory".into());
            }
            let ok = x.shm_attach(seg, id as u32, false)?.check();
            // it goes away with the last user
            libc::shmctl(id, libc::IPC_RMID, std::ptr::null_mut());
            ok?;
            std::slice::from_raw_parts_mut(p.cast::<u32>(), W * H)
        };
        let (lo, hi) = (x.setup().min_keycode, x.setup().max_keycode);
        let map = x.get_keyboard_mapping(lo, hi - lo + 1)?.reply()?;
        let keys = map.keysyms.chunks(map.keysyms_per_keycode as usize).map(|k| k.to_vec()).collect();
        x.map_window(win)?;
        x.flush()?;
        Ok(Window { x, win, gc, seg, depth: s.root_depth, keys, key_min: lo as usize, canvas: Canvas { px, font: load_font() } })
    }

    /// Lines `y` to `y + h` to the screen; returns when the server has read them.
    fn put(&self, y: usize, h: usize) -> Result<(), Box<dyn Error>> {
        let (w16, y16) = (W as u16, y as i16);
        self.x.shm_put_image(self.win, self.gc, w16, H as u16, 0, y as u16, w16, h as u16, 0, y16, self.depth,
                             ImageFormat::Z_PIXMAP.into(), false, self.seg, 0)?;
        self.x.sync()?;
        Ok(())
    }

    fn key(&self, e: &KeyPressEvent) -> Key {
        // SYM and a key: Escape, Tab and arrows are there
        let state = u16::from(e.state);
        let shift = (state & 1) as usize;
        let at = if state & 0xa0 != 0 { 4 + shift } else if state & 0x6000 != 0 { 2 + shift } else { 0 };
        let syms = self.keys.get((e.detail as usize).wrapping_sub(self.key_min));
        match syms.and_then(|k| k.get(at)).copied().unwrap_or(0) {
            0x20 | 0xff0d | 0xff8d => Key::Shoot,
            0x66 | 0xff51 | 0xff53 | 0xff09 => Key::Switch, // f, left, right, tab
            0x76 => Key::Last,
            0xff52 => Key::Up,
            0xff54 => Key::Down,
            0xff1b | 0x71 | 0xff08 => Key::Close, // esc, q, backspace
            _ => Key::Other,
        }
    }
}

#[derive(PartialEq, Clone, Copy)]
enum Key {
    Shoot,
    Switch,
    Last,
    Up,
    Down,
    Close,
    Other,
}

/// One picture (W x VIEW_H) until a key, a tap or 20 seconds.
pub fn show(small: &[u32]) -> Result<(), Box<dyn Error>> {
    let w = Window::open("Photo")?;
    let y = (H - VIEW_H) / 2;
    w.canvas.px.fill(0);
    w.canvas.px[y * W..][..W * VIEW_H].copy_from_slice(small);
    let end = Instant::now() + Duration::from_secs(20);
    while Instant::now() < end {
        while let Some(e) = w.x.poll_for_event()? {
            match e {
                Event::Expose(_) => w.put(0, H)?,
                Event::KeyPress(_) | Event::ButtonPress(_) | Event::ClientMessage(_) => return Ok(()),
                _ => (),
            }
        }
        std::thread::sleep(Duration::from_millis(50));
    }
    Ok(())
}

/* ---- camera thread ------------------------------------------------------- */

enum Cmd {
    Shoot,
    Switch,
    Focus(f32, f32),
    Bias(f32),
    Pause(bool),
}

#[derive(Clone, Copy, Default)]
struct Info {
    seconds: f32,
    gain: f32,
    front: bool,
    fps: f32,
}

enum Ev {
    Frame(Vec<u32>, Info),
    /// None: still looking
    Focus(f32, f32, Option<bool>),
    Shutter,
    Saved(Result<Photo, String>),
    Failed(String),
}

struct Worker {
    ev: SyncSender<Ev>,
    /// drawn pictures come back to be used again
    spare: Receiver<Vec<u32>>,
    preview: Option<Preview>,
    last: Instant,
    fps: f32,
}

impl Worker {
    fn draw(&mut self, c: &Camera) {
        let dt = self.last.elapsed().as_secs_f32();
        self.last = Instant::now();
        self.fps += (1.0 / dt.max(0.001) - self.fps) * 0.1;
        // none back yet: the screen is behind, leave this frame out
        let Ok(mut buf) = self.spare.try_recv() else { return };
        if !self.preview.as_ref().is_some_and(|p| p.is_for(c.mode)) {
            self.preview = Some(Preview::new(c.mode, W, VIEW_H));
        }
        self.preview.as_mut().unwrap().run(c.mode, &c.px, c.balance, c.boost(), &mut buf);
        let info = Info {
            seconds: c.exposure.seconds(c.mode),
            gain: c.exposure.gain as f32 / 256.0,
            front: c.is_front(),
            fps: self.fps,
        };
        let _ = self.ev.send(Ev::Frame(buf, info));
    }

    fn focus(&mut self, c: &mut Camera, x: f32, y: f32) -> std::io::Result<()> {
        if c.is_front() {
            return Ok(());
        }
        let _ = self.ev.send(Ev::Focus(x, y, None));
        let ok = c.autofocus((x, y), &mut |c| self.draw(c))?;
        let _ = self.ev.send(Ev::Focus(x, y, Some(ok)));
        Ok(())
    }

    /// Until the window goes away.
    fn run(&mut self, cmd: &Receiver<Cmd>, mut front: bool) -> std::io::Result<()> {
        let (mut paused, mut bias) = (false, 0.0);
        let mut cam: Option<Camera> = None;
        let mut focused = false;
        loop {
            let c = if paused || Path::new(ASLEEP).exists() {
                None
            } else {
                match cmd.try_recv() {
                    Ok(c) => Some(c),
                    Err(TryRecvError::Empty) => None,
                    Err(TryRecvError::Disconnected) => return Ok(()),
                }
            };
            if paused || Path::new(ASLEEP).exists() {
                // the camera is off while nobody can see it
                if let Some(c) = cam.take() {
                    front = c.is_front();
                }
                match cmd.recv_timeout(Duration::from_millis(300)) {
                    Ok(Cmd::Pause(p)) => paused = p,
                    Ok(_) | Err(RecvTimeoutError::Timeout) => (),
                    Err(RecvTimeoutError::Disconnected) => return Ok(()),
                }
                continue;
            }
            if let Some(Cmd::Pause(p)) = c {
                paused = p;
                continue;
            }
            if cam.is_none() {
                cam = Some(Camera::open(front)?);
                focused = false;
            }
            let cam = cam.as_mut().unwrap();
            cam.bias = bias;
            // just opened or switched: focus and photo need the right brightness first
            if matches!(c, Some(Cmd::Shoot | Cmd::Focus(..))) {
                cam.settle(|c| self.draw(c))?;
            }
            match c {
                Some(Cmd::Shoot) => {
                    if !focused && !cam.is_front() {
                        self.focus(cam, 0.5, 0.5)?;
                        focused = true;
                    }
                    let _ = self.ev.send(Ev::Shutter);
                    let shot = cam.shoot()?;
                    let ev = self.ev.clone();
                    std::thread::spawn(move || {
                        let _ = ev.send(Ev::Saved(save::save(shot, W, VIEW_H)));
                    });
                }
                Some(Cmd::Switch) => {
                    cam.switch(!cam.is_front())?;
                    focused = false;
                }
                Some(Cmd::Focus(x, y)) => {
                    self.focus(cam, x, y)?;
                    focused = true;
                }
                Some(Cmd::Bias(b)) => bias = b,
                Some(Cmd::Pause(_)) | None => (),
            }
            cam.frame()?;
            self.draw(cam);
            if !cam.is_front() && cam.settled && (!focused || cam.wants_focus()) {
                self.focus(cam, 0.5, 0.5)?;
                focused = true;
            }
        }
    }
}

/* ---- the app ------------------------------------------------------------- */

struct App {
    w: Window,
    cmd: Sender<Cmd>,
    info: Info,
    /// where, result, until when
    focus: Option<(f32, f32, Option<bool>, Instant)>,
    message: Option<(String, u32, Instant)>,
    flash: Option<Instant>,
    /// taken but not saved yet
    saving: usize,
    /// asked for but not taken yet
    pending: usize,
    last: Option<Photo>,
    viewing: bool,
    bias: i32,
    dead: bool,
}

impl App {
    fn say(&mut self, s: String, c: u32, secs: u64) {
        self.message = Some((s, c, Instant::now() + Duration::from_secs(secs)));
    }

    fn buttons(&mut self) {
        let c = &mut self.w.canvas;
        c.rect(0, VIEW_H, W, H - VIEW_H, BG);
        let busy = self.pending > 0;
        c.ring(SHUTTER.0, BUTTON_Y, SHUTTER.1 as f32 - 5.0, SHUTTER.1 as f32, if busy { WARN } else { FG });
        c.ring(SHUTTER.0, BUTTON_Y, -1.0, SHUTTER.1 as f32 - 11.0, if busy { DIM } else { FG });
        c.ring(SWITCH.0, BUTTON_Y, -1.0, SWITCH.1 as f32, DIM);
        let name = if self.info.front { "front" } else { "rear" };
        let x = SWITCH.0 as usize - c.width(name, 22.0) / 2;
        c.text(x, BUTTON_Y as usize + 7, name, 22.0, FG);
        if let Some(p) = &self.last {
            c.thumbnail(LAST, &p.small);
        }
        let (x, y, w, h) = LAST;
        c.frame(x as i32 - 3, y as i32 - 3, w as i32 + 6, h as i32 + 6, if self.saving > 0 { WARN } else { DIM });
    }

    /// Over the picture.
    fn overlay(&mut self) {
        let c = &mut self.w.canvas;
        let shade = |c: &mut Canvas, y: usize, h: usize| {
            for p in &mut c.px[y * W..(y + h) * W] {
                *p = *p >> 1 & 0x7f7f7f;
            }
        };
        c.ring(W as i32 - 34, 34, -1.0, 24.0, DIM);
        for i in -9..=9i32 {
            for (x, y) in [(i, i), (i, -i)] {
                let at = (34 + y) as usize * W + (W as i32 - 34 + x) as usize;
                c.px[at] = FG;
                c.px[at + 1] = FG;
            }
        }
        let now = Instant::now();
        if self.message.as_ref().is_some_and(|m| m.2 < now) {
            self.message = None;
        }
        shade(c, VIEW_H - 34, 34);
        if let Some((s, col, _)) = &self.message {
            c.text(14, VIEW_H - 10, s, 21.0, *col);
        } else if self.viewing {
            let name = self.last.as_ref().and_then(|p| p.path.file_name()).map_or("".into(), |n| n.to_string_lossy());
            c.text(14, VIEW_H - 10, &name, 21.0, FG);
        } else if self.info.seconds > 0.0 {
            let mut s = format!("1/{:.0} s   gain {:.1}", 1.0 / self.info.seconds, self.info.gain);
            if self.bias != 0 {
                s += &format!("   {:+.1}", self.bias as f32 / 2.0);
            }
            c.text(14, VIEW_H - 10, &s, 21.0, FG);
            if std::env::var_os("CAMERA_FPS").is_some() {
                c.text(560, VIEW_H - 10, &format!("{:.0} fps", self.info.fps), 21.0, FG);
            }
        }
        if self.viewing {
            return;
        }
        if self.focus.is_some_and(|f| f.2.is_some() && f.3 < now) {
            self.focus = None;
        }
        if let Some((x, y, ok, _)) = self.focus {
            let col = match ok {
                None => FG,
                Some(true) => GOOD,
                Some(false) => WARN,
            };
            let (hw, hh) = (W as i32 / 6, VIEW_H as i32 / 6);
            let x = ((x * W as f32) as i32).clamp(hw, W as i32 - hw);
            let y = ((y * VIEW_H as f32) as i32).clamp(hh, VIEW_H as i32 - hh);
            c.frame(x - hw, y - hh, 2 * hw, 2 * hh, col);
        }
    }

    fn picture(&mut self, buf: &[u32]) -> Result<(), Box<dyn Error>> {
        self.w.canvas.px[..W * VIEW_H].copy_from_slice(buf);
        if self.flash.is_some_and(|t| t.elapsed() < Duration::from_millis(120)) {
            for p in &mut self.w.canvas.px[..W * VIEW_H] {
                *p = blend(*p, 0xffffff, 0.6);
            }
        }
        self.overlay();
        self.w.put(0, VIEW_H)
    }

    fn bottom(&mut self) -> Result<(), Box<dyn Error>> {
        self.buttons();
        self.w.put(VIEW_H, H - VIEW_H)
    }

    fn view_last(&mut self, on: bool) -> Result<(), Box<dyn Error>> {
        self.viewing = on && self.last.is_some();
        if let (true, Some(p)) = (self.viewing, &self.last) {
            self.w.canvas.px[..W * VIEW_H].copy_from_slice(&p.small);
            self.overlay();
            self.w.put(0, VIEW_H)?;
        } else if on {
            self.say("no photo yet".into(), FG, 2);
        }
        Ok(())
    }

    /// False: close the app.
    fn act(&mut self, k: Key) -> Result<bool, Box<dyn Error>> {
        if self.viewing {
            self.view_last(false)?;
            // any key leaves the photo; the shutter also takes the next one
            if k != Key::Shoot {
                return Ok(true);
            }
        }
        match k {
            Key::Shoot if self.dead => (),
            // raw photos are big: three at a time
            Key::Shoot if self.saving + self.pending >= 3 => self.say("still saving...".into(), WARN, 2),
            Key::Shoot => {
                self.pending += 1;
                self.cmd.send(Cmd::Shoot).ok();
                self.bottom()?;
            }
            Key::Switch => {
                self.focus = None;
                self.cmd.send(Cmd::Switch).ok();
            }
            Key::Last => self.view_last(true)?,
            Key::Up | Key::Down => {
                self.bias = (self.bias + if k == Key::Up { 1 } else { -1 }).clamp(-4, 4);
                self.cmd.send(Cmd::Bias(self.bias as f32 / 2.0)).ok();
            }
            Key::Close => return Ok(false),
            Key::Other => (),
        }
        Ok(true)
    }

    fn tap(&mut self, x: i32, y: i32) -> Result<bool, Box<dyn Error>> {
        let near = |cx: i32, cy: i32, r: i32| (x - cx).pow(2) + (y - cy).pow(2) <= r * r;
        if near(W as i32 - 34, 34, 48) {
            return self.act(Key::Close);
        }
        if y >= VIEW_H as i32 {
            return if near(SHUTTER.0, BUTTON_Y, 90) {
                self.act(Key::Shoot)
            } else if x < 230 {
                self.act(Key::Switch)
            } else if x > 490 {
                self.act(if self.viewing { Key::Other } else { Key::Last })
            } else {
                Ok(true)
            };
        }
        if self.viewing {
            return self.act(Key::Other);
        }
        if !self.info.front {
            self.cmd.send(Cmd::Focus(x as f32 / W as f32, y as f32 / VIEW_H as f32)).ok();
        }
        Ok(true)
    }
}

pub fn run(front: bool) -> Result<(), Box<dyn Error>> {
    let w = Window::open("Camera")?;
    w.canvas.px.fill(BG);
    let (cmd, cmds) = channel();
    let (ev_tx, evs) = sync_channel(4);
    let (give, spare) = channel();
    for _ in 0..2 {
        give.send(vec![0u32; W * VIEW_H])?;
    }
    let ev = ev_tx.clone();
    let worker = std::thread::spawn(move || {
        let mut wk = Worker { ev, spare, preview: None, last: Instant::now(), fps: 0.0 };
        if let Err(e) = wk.run(&cmds, front) {
            let _ = wk.ev.send(Ev::Failed(e.to_string()));
        }
    });
    drop(ev_tx);
    let mut app = App {
        w,
        cmd,
        info: Info { front, ..Default::default() },
        focus: None,
        message: None,
        flash: None,
        saving: 0,
        pending: 0,
        last: None,
        viewing: false,
        bias: 0,
        dead: false,
    };
    let mut open = true;
    let (mut hidden, mut looked) = (false, Instant::now());
    while open {
        // on another workspace: i3 hides the window's parent, which sends no event
        if looked.elapsed() > Duration::from_millis(500) {
            looked = Instant::now();
            let state = app.w.x.get_window_attributes(app.w.win)?.reply()?.map_state;
            if hidden != (state != MapState::VIEWABLE) {
                hidden = !hidden;
                app.cmd.send(Cmd::Pause(hidden)).ok();
            }
        }
        match evs.recv_timeout(Duration::from_millis(20)) {
            Ok(Ev::Frame(buf, info)) => {
                let turned = info.front != app.info.front;
                app.info = info;
                if !app.viewing {
                    app.picture(&buf)?;
                }
                give.send(buf).ok();
                if turned {
                    app.bottom()?;
                }
            }
            Ok(Ev::Focus(x, y, ok)) => app.focus = Some((x, y, ok, Instant::now() + Duration::from_millis(900))),
            Ok(Ev::Shutter) => {
                app.flash = Some(Instant::now());
                app.pending = app.pending.saturating_sub(1);
                app.saving += 1;
                app.bottom()?;
                // the old picture stays bright until the camera is back
                for p in &mut app.w.canvas.px[..W * VIEW_H] {
                    *p = blend(*p, 0xffffff, 0.6);
                }
                app.w.put(0, VIEW_H)?;
            }
            Ok(Ev::Saved(r)) => {
                app.saving -= 1;
                match r {
                    Ok(p) => {
                        app.say(format!("saved {}", p.path.file_name().unwrap_or_default().to_string_lossy()), GOOD, 3);
                        app.last = Some(p);
                    }
                    Err(e) => app.say(e, WARN, 8),
                }
                app.bottom()?;
            }
            Ok(Ev::Failed(e)) => {
                eprintln!("camera: {e}");
                app.dead = true;
                app.pending = 0;
                app.say(e.lines().next().unwrap_or("").into(), WARN, 3600);
                app.overlay();
                app.w.put(0, VIEW_H)?;
                app.bottom()?;
            }
            Err(_) => (),
        }
        while let Some(e) = app.w.x.poll_for_event()? {
            open &= match e {
                Event::Expose(e) if e.count == 0 => {
                    app.buttons();
                    app.w.put(0, H)?;
                    true
                }
                Event::KeyPress(e) => {
                    let k = app.w.key(&e);
                    app.act(k)?
                }
                Event::ButtonPress(e) if e.detail == 1 => app.tap(e.event_x as i32, e.event_y as i32)?,
                Event::ClientMessage(_) => false,
                _ => true,
            };
        }
    }
    // finish what was taken, with the camera off already
    let App { w, cmd, mut saving, pending, .. } = app;
    saving += pending;
    drop(w);
    drop(cmd);
    drop(give);
    while saving > 0 {
        match evs.recv() {
            Ok(Ev::Saved(r)) => {
                if let Err(e) = r {
                    eprintln!("camera: {e}");
                }
                saving -= 1;
            }
            Ok(Ev::Failed(_)) | Err(_) => break,
            Ok(_) => (),
        }
    }
    while evs.recv().is_ok() {}
    let _ = worker.join();
    Ok(())
}
