// SPDX-License-Identifier: MIT
//! The app's window in Sway: Wayland, drawn by the GPU (`gl`).

use crate::gl::Screen;
use crate::ui::{Input, Key, H, W};
use std::error::Error;
use std::time::{Duration, Instant};
use wayland_client::globals::{registry_queue_init, GlobalListContents};
use wayland_client::protocol::{wl_callback, wl_compositor, wl_keyboard, wl_pointer, wl_registry, wl_seat, wl_surface};
use wayland_client::{delegate_noop, Connection, Dispatch, EventQueue, Proxy, QueueHandle, WEnum};
use wayland_protocols::xdg::shell::client::{xdg_surface, xdg_toplevel, xdg_wm_base};

#[derive(Default)]
struct State {
    input: Vec<Input>,
    configured: bool,
    at: (f64, f64),
    /// SYM is down
    sym: bool,
    /// asked to be told of the next frame, and not told yet
    waiting: Option<Instant>,
}

pub struct Window {
    // before the connection: it goes away first
    pub gl: Screen,
    state: State,
    queue: EventQueue<State>,
    surface: wl_surface::WlSurface,
    conn: Connection,
}

impl Window {
    pub fn open(title: &str) -> Result<Window, Box<dyn Error>> {
        let conn = Connection::connect_to_env()?;
        let (globals, mut queue) = registry_queue_init::<State>(&conn)?;
        let q = queue.handle();
        let compositor: wl_compositor::WlCompositor = globals.bind(&q, 1..=4, ())?;
        let shell: xdg_wm_base::XdgWmBase = globals.bind(&q, 1..=1, ())?;
        let _seat: wl_seat::WlSeat = globals.bind(&q, 1..=4, ())?;
        let surface = compositor.create_surface(&q, ());
        // the GPU first: without one there is no window at all
        let gl = Screen::open(conn.backend().display_ptr().cast(), surface.id().as_ptr().cast())?;
        let top = shell.get_xdg_surface(&surface, &q, ()).get_toplevel(&q, ());
        top.set_title(title.into());
        top.set_app_id("camera".into());
        top.set_fullscreen(None);
        surface.commit();
        let mut state = State::default();
        while !state.configured {
            queue.blocking_dispatch(&mut state)?;
        }
        state.input.push(Input::Expose);
        Ok(Window { gl, state, queue, surface, conn })
    }

    /// What was drawn to the window, and a note when it has been seen.
    pub fn present(&mut self) -> Result<(), Box<dyn Error>> {
        if self.state.waiting.is_none() {
            self.surface.frame(&self.queue.handle(), ());
            self.state.waiting = Some(Instant::now());
        }
        Ok(self.gl.present()?)
    }

    /// On another workspace: Sway asks for no more frames.
    pub fn hidden(&self) -> bool {
        self.state.waiting.is_some_and(|t| t.elapsed() > Duration::from_millis(700))
    }

    pub fn poll(&mut self) -> Result<Vec<Input>, Box<dyn Error>> {
        self.queue.dispatch_pending(&mut self.state)?;
        self.conn.flush()?;
        if let Some(r) = self.queue.prepare_read() {
            let mut p = libc::pollfd { fd: std::os::fd::AsRawFd::as_raw_fd(&r.connection_fd()), events: libc::POLLIN, revents: 0 };
            if unsafe { libc::poll(&mut p, 1, 0) } > 0 {
                r.read()?;
            }
        }
        self.queue.dispatch_pending(&mut self.state)?;
        Ok(std::mem::take(&mut self.state.input))
    }
}

impl Dispatch<wl_registry::WlRegistry, GlobalListContents> for State {
    fn event(_: &mut Self, _: &wl_registry::WlRegistry, _: wl_registry::Event, _: &GlobalListContents, _: &Connection, _: &QueueHandle<Self>) {}
}
delegate_noop!(State: ignore wl_compositor::WlCompositor);
delegate_noop!(State: ignore wl_surface::WlSurface);

impl Dispatch<wl_callback::WlCallback, ()> for State {
    fn event(s: &mut Self, _: &wl_callback::WlCallback, _: wl_callback::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        s.waiting = None;
    }
}

impl Dispatch<xdg_wm_base::XdgWmBase, ()> for State {
    fn event(_: &mut Self, b: &xdg_wm_base::XdgWmBase, e: xdg_wm_base::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_wm_base::Event::Ping { serial } = e {
            b.pong(serial);
        }
    }
}

impl Dispatch<xdg_surface::XdgSurface, ()> for State {
    fn event(s: &mut Self, x: &xdg_surface::XdgSurface, e: xdg_surface::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_surface::Event::Configure { serial } = e {
            x.ack_configure(serial);
            s.configured = true;
        }
    }
}

impl Dispatch<xdg_toplevel::XdgToplevel, ()> for State {
    fn event(s: &mut Self, _: &xdg_toplevel::XdgToplevel, e: xdg_toplevel::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        if let xdg_toplevel::Event::Close = e {
            s.input.push(Input::Close);
        }
    }
}

impl Dispatch<wl_seat::WlSeat, ()> for State {
    fn event(_: &mut Self, seat: &wl_seat::WlSeat, e: wl_seat::Event, _: &(), _: &Connection, q: &QueueHandle<Self>) {
        if let wl_seat::Event::Capabilities { capabilities: WEnum::Value(c) } = e {
            if c.contains(wl_seat::Capability::Keyboard) {
                seat.get_keyboard(q, ());
            }
            if c.contains(wl_seat::Capability::Pointer) {
                seat.get_pointer(q, ());
            }
        }
    }
}

impl Dispatch<wl_pointer::WlPointer, ()> for State {
    fn event(s: &mut Self, p: &wl_pointer::WlPointer, e: wl_pointer::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        match e {
            wl_pointer::Event::Enter { serial, surface_x, surface_y, .. } => {
                p.set_cursor(serial, None, 0, 0);
                s.at = (surface_x, surface_y);
            }
            wl_pointer::Event::Motion { surface_x, surface_y, .. } => s.at = (surface_x, surface_y),
            // the left button
            wl_pointer::Event::Button { button: 0x110, state: WEnum::Value(wl_pointer::ButtonState::Pressed), .. } => {
                let at = |v: f64, end: usize| (v as i32).clamp(0, end as i32 - 1);
                s.input.push(Input::Tap(at(s.at.0, W), at(s.at.1, H)));
            }
            _ => (),
        }
    }
}

impl Dispatch<wl_keyboard::WlKeyboard, ()> for State {
    fn event(s: &mut Self, _: &wl_keyboard::WlKeyboard, e: wl_keyboard::Event, _: &(), _: &Connection, _: &QueueHandle<Self>) {
        match e {
            // Mod3 and Mod5, see rootfs-overlay/etc/sway/q5.xkb
            wl_keyboard::Event::Modifiers { mods_depressed, mods_latched, mods_locked, .. } => {
                s.sym = (mods_depressed | mods_latched | mods_locked) & 0xa0 != 0;
            }
            // the keys' numbers are those of linux/input-event-codes.h
            wl_keyboard::Event::Key { key, state: WEnum::Value(wl_keyboard::KeyState::Pressed), .. } => {
                s.input.push(Input::Key(match (key, s.sym) {
                    (57 | 28 | 96, false) => Key::Shoot,
                    // f, tab, left, right; SYM and space, h, l are tab, left, right
                    (33, false) | (15 | 105 | 106, _) | (57 | 35 | 38, true) => Key::Switch,
                    (47, false) => Key::Last,
                    (103 | 115, _) | (37, true) => Key::Up,
                    (108 | 114, _) | (36, true) => Key::Down,
                    (1 | 14, _) | (16, false) => Key::Close,
                    _ => Key::Other,
                }));
            }
            _ => (),
        }
    }
}
