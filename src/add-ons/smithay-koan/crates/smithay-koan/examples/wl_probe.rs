//! A Wayland client that can only be Wayland: it connects to
//! $WAYLAND_DISPLAY (no X fallback exists in it), opens an xdg toplevel,
//! draws an animated pattern into shared memory, and prints every
//! configure, frame, pointer and key event it gets. For checking a server
//! from inside the OS.
//!
//!     wl_probe [TITLE] [SECONDS]

use std::{
    io::{Seek, SeekFrom, Write},
    os::fd::AsFd,
    time::{Duration, Instant},
};

use wayland_client::{
    Connection, Dispatch, QueueHandle, WEnum, delegate_noop,
    globals::{GlobalListContents, registry_queue_init},
    protocol::{
        wl_buffer::WlBuffer,
        wl_callback::{self, WlCallback},
        wl_compositor::WlCompositor,
        wl_keyboard::{self, WlKeyboard},
        wl_output::{self, WlOutput},
        wl_pointer::{self, WlPointer},
        wl_registry::WlRegistry,
        wl_seat::WlSeat,
        wl_shm::{Format, WlShm},
        wl_shm_pool::WlShmPool,
        wl_surface::{self, WlSurface},
    },
};
use wayland_protocols::xdg::shell::client::{
    xdg_surface::{self, XdgSurface},
    xdg_toplevel::{self, XdgToplevel},
    xdg_wm_base::{self, XdgWmBase},
};

struct Probe {
    compositor: WlCompositor,
    shm: WlShm,
    surface: Option<WlSurface>,
    xdg: Option<XdgSurface>,
    size: (i32, i32),
    configured: bool,
    closed: bool,
    frames: u32,
    frame_pending: bool,
    scale: i32,
}

impl Probe {
    fn draw(&mut self, qh: &QueueHandle<Probe>) {
        let (w, h) = self.size;
        let (pw, ph) = (w * self.scale, h * self.scale);
        let mut file = tempfile::tempfile().expect("shm file");
        let shade = (self.frames * 4 % 256) as u8;
        let mut bytes = Vec::with_capacity((pw * ph * 4) as usize);
        for y in 0..ph {
            for x in 0..pw {
                let stripe = ((x / (8 * self.scale)) + (y / (8 * self.scale))) % 2 == 0;
                let (r, g, b) = if stripe {
                    (0x20, shade, 0xe0)
                } else {
                    (0xf0, 0x90, shade)
                };
                bytes.extend_from_slice(&[b, g, r, 0xff]);
            }
        }
        file.write_all(&bytes).expect("shm write");
        file.seek(SeekFrom::Start(0)).ok();
        let pool = self
            .shm
            .create_pool(file.as_fd(), bytes.len() as i32, qh, ());
        let buffer = pool.create_buffer(0, pw, ph, pw * 4, Format::Argb8888, qh, ());
        pool.destroy();
        let surface = self.surface.as_ref().unwrap();
        surface.set_buffer_scale(self.scale);
        surface.attach(Some(&buffer), 0, 0);
        surface.damage_buffer(0, 0, pw, ph);
        surface.frame(qh, ());
        surface.commit();
        self.frame_pending = true;
    }
}

fn main() {
    let mut args = std::env::args().skip(1);
    let title = args.next().unwrap_or_else(|| "koan probe".into());
    let seconds: u64 = args.next().and_then(|s| s.parse().ok()).unwrap_or(30);

    let conn = match Connection::connect_to_env() {
        Ok(c) => c,
        Err(err) => {
            eprintln!("probe: no Wayland display: {err}");
            std::process::exit(1);
        }
    };
    let (globals, mut queue) = registry_queue_init::<Probe>(&conn).expect("registry");
    let qh = queue.handle();
    for g in globals.contents().clone_list() {
        println!("probe: global {} v{}", g.interface, g.version);
    }
    let compositor: WlCompositor = globals.bind(&qh, 1..=6, ()).expect("wl_compositor");
    let shm: WlShm = globals.bind(&qh, 1..=1, ()).expect("wl_shm");
    let wm_base: XdgWmBase = globals.bind(&qh, 1..=6, ()).expect("xdg_wm_base");
    if let Ok(seat) = globals.bind::<WlSeat, _, _>(&qh, 1..=7, ()) {
        seat.get_pointer(&qh, ());
        seat.get_keyboard(&qh, ());
    }
    let _output: Option<WlOutput> = globals.bind(&qh, 1..=4, ()).ok();

    let mut probe = Probe {
        compositor,
        shm,
        surface: None,
        xdg: None,
        size: (320, 200),
        configured: false,
        closed: false,
        frames: 0,
        frame_pending: false,
        scale: 1,
    };
    let surface = probe.compositor.create_surface(&qh, ());
    let xdg = wm_base.get_xdg_surface(&surface, &qh, ());
    let toplevel = xdg.get_toplevel(&qh, ());
    toplevel.set_title(title.clone());
    toplevel.set_app_id("org.koan.WlProbe".into());
    surface.commit();
    probe.surface = Some(surface);
    probe.xdg = Some(xdg);
    println!("probe: connected, toplevel {title:?}");

    let end = Instant::now() + Duration::from_secs(seconds);
    while !probe.closed && Instant::now() < end {
        queue.blocking_dispatch(&mut probe).expect("dispatch");
        if probe.configured && !probe.frame_pending {
            probe.draw(&qh);
        }
    }
    println!(
        "probe: done after {} frames{}",
        probe.frames,
        if probe.closed { " (closed)" } else { "" }
    );
    let _ = conn.flush();
    let _ = toplevel;
    std::thread::sleep(Duration::from_millis(100));
}

impl Dispatch<WlRegistry, GlobalListContents> for Probe {
    fn event(
        _: &mut Self,
        _: &WlRegistry,
        _: <WlRegistry as wayland_client::Proxy>::Event,
        _: &GlobalListContents,
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
    }
}

delegate_noop!(Probe: ignore WlCompositor);
delegate_noop!(Probe: ignore WlShm);
delegate_noop!(Probe: ignore WlShmPool);
delegate_noop!(Probe: ignore WlBuffer);
delegate_noop!(Probe: ignore WlSeat);

impl Dispatch<WlOutput, ()> for Probe {
    fn event(
        _: &mut Self,
        _: &WlOutput,
        event: wl_output::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            wl_output::Event::Mode {
                width,
                height,
                refresh,
                ..
            } => {
                println!("probe: output mode {width}x{height} {refresh} mHz")
            }
            wl_output::Event::Scale { factor } => println!("probe: output scale {factor}"),
            _ => {}
        }
    }
}

impl Dispatch<WlSurface, ()> for Probe {
    fn event(
        probe: &mut Self,
        _: &WlSurface,
        event: wl_surface::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            wl_surface::Event::Enter { .. } => println!("probe: surface entered the output"),
            wl_surface::Event::PreferredBufferScale { factor } => {
                println!("probe: preferred buffer scale {factor}");
                probe.scale = factor.max(1);
            }
            _ => {}
        }
    }
}

impl Dispatch<WlCallback, ()> for Probe {
    fn event(
        probe: &mut Self,
        _: &WlCallback,
        event: wl_callback::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let wl_callback::Event::Done { .. } = event {
            probe.frames += 1;
            probe.frame_pending = false;
            if probe.frames == 1 || probe.frames.is_multiple_of(60) {
                println!("probe: frame {}", probe.frames);
            }
        }
    }
}

impl Dispatch<XdgWmBase, ()> for Probe {
    fn event(
        _: &mut Self,
        base: &XdgWmBase,
        event: xdg_wm_base::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let xdg_wm_base::Event::Ping { serial } = event {
            base.pong(serial);
        }
    }
}

impl Dispatch<XdgSurface, ()> for Probe {
    fn event(
        probe: &mut Self,
        xdg: &XdgSurface,
        event: xdg_surface::Event,
        _: &(),
        _: &Connection,
        qh: &QueueHandle<Self>,
    ) {
        if let xdg_surface::Event::Configure { serial } = event {
            xdg.ack_configure(serial);
            probe.configured = true;
            if !probe.frame_pending {
                probe.draw(qh);
            }
        }
    }
}

impl Dispatch<XdgToplevel, ()> for Probe {
    fn event(
        probe: &mut Self,
        _: &XdgToplevel,
        event: xdg_toplevel::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            xdg_toplevel::Event::Configure {
                width,
                height,
                states,
            } => {
                let states: Vec<u32> = states
                    .as_chunks::<4>()
                    .0
                    .iter()
                    .map(|c| u32::from_ne_bytes(*c))
                    .collect();
                println!("probe: configure {width}x{height} states {states:?}");
                if width > 0 && height > 0 {
                    probe.size = (width, height);
                }
            }
            xdg_toplevel::Event::Close => {
                println!("probe: close requested");
                probe.closed = true;
            }
            _ => {}
        }
    }
}

impl Dispatch<WlPointer, ()> for Probe {
    fn event(
        _: &mut Self,
        _: &WlPointer,
        event: wl_pointer::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            wl_pointer::Event::Enter {
                surface_x,
                surface_y,
                ..
            } => {
                println!("probe: pointer enter {surface_x:.0},{surface_y:.0}")
            }
            wl_pointer::Event::Leave { .. } => println!("probe: pointer leave"),
            wl_pointer::Event::Button { button, state, .. } => {
                let pressed = matches!(state, WEnum::Value(wl_pointer::ButtonState::Pressed));
                println!(
                    "probe: button {button:#x} {}",
                    if pressed { "down" } else { "up" }
                )
            }
            wl_pointer::Event::Axis { axis, value, .. } => println!("probe: axis {axis:?} {value}"),
            _ => {}
        }
    }
}

impl Dispatch<WlKeyboard, ()> for Probe {
    fn event(
        _: &mut Self,
        _: &WlKeyboard,
        event: wl_keyboard::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            wl_keyboard::Event::Enter { .. } => println!("probe: keyboard enter"),
            wl_keyboard::Event::Leave { .. } => println!("probe: keyboard leave"),
            wl_keyboard::Event::Key { key, state, .. } => {
                let pressed = matches!(state, WEnum::Value(wl_keyboard::KeyState::Pressed));
                println!("probe: key {key} {}", if pressed { "down" } else { "up" })
            }
            _ => {}
        }
    }
}
