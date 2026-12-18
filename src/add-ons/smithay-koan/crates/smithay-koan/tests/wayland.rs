//! Real Wayland clients (wayland-client) against the server running on its
//! own thread, with a stand-in for app_server: the window callbacks record
//! what app_server would be asked to do, and the test answers through the
//! command queue as app_server's bridge does (WINDOW_READY, input,
//! configures). One server at a time: the tests take a lock.

use std::{
    ffi::{CStr, c_char, c_void},
    io::Write,
    os::{fd::AsFd, unix::net::UnixStream},
    path::PathBuf,
    sync::{Mutex, MutexGuard, OnceLock},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

use smithay_koan::{
    ffi::{self, WindowCallbacks},
    frame,
    queue::{
        KOAN_CMD_KEYBOARD_FOCUS, KOAN_CMD_KEYBOARD_KEY, KOAN_CMD_KEYBOARD_LAYOUT,
        KOAN_CMD_OUTPUT_MODE, KOAN_CMD_POINTER_BUTTON, KOAN_CMD_POINTER_MOTION,
        KOAN_CMD_POPUP_READY, KOAN_CMD_TOPLEVEL_CLOSE, KOAN_CMD_TOPLEVEL_CONFIGURE,
        KOAN_CMD_WINDOW_READY, KOAN_STATE_KEEP, Payload, Queue,
    },
    server,
};
use wayland_client::{
    Connection, Dispatch, EventQueue, QueueHandle, WEnum, delegate_noop,
    globals::{GlobalListContents, registry_queue_init},
    protocol::{
        wl_buffer::WlBuffer,
        wl_callback::{self, WlCallback},
        wl_compositor::WlCompositor,
        wl_keyboard::{self, WlKeyboard},
        wl_pointer::{self, WlPointer},
        wl_registry::WlRegistry,
        wl_seat::WlSeat,
        wl_shm::{Format, WlShm},
        wl_shm_pool::WlShmPool,
        wl_subcompositor::WlSubcompositor,
        wl_subsurface::WlSubsurface,
        wl_surface::{self, WlSurface},
    },
};
use wayland_protocols::xdg::shell::client::{
    xdg_popup::{self, XdgPopup},
    xdg_positioner::{Anchor, Gravity, XdgPositioner},
    xdg_surface::{self, XdgSurface},
    xdg_toplevel::{self, XdgToplevel},
    xdg_wm_base::{self, XdgWmBase},
};

const RED: u32 = 0xffff_0000;
const BLUE: u32 = 0xff00_00ff;

// ---------------------------------------------------------------------------
// The stand-in for app_server
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq)]
enum Native {
    Create {
        toplevel: usize,
        width: i32,
        height: i32,
        title: Option<String>,
        pid: i32,
    },
    Destroy {
        window: usize,
    },
    Title {
        window: usize,
        title: String,
    },
    Buffer {
        window: usize,
        width: i32,
        height: i32,
        scale: f32,
        acked: (i32, i32),
        pixels: Vec<u32>,
    },
    Visible {
        window: usize,
        visible: bool,
    },
    State {
        window: usize,
        maximized: i32,
        fullscreen: i32,
    },
    Popup {
        popup: usize,
        toplevel: usize,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
    },
}

static EVENTS: Mutex<Vec<Native>> = Mutex::new(Vec::new());

fn record(event: Native) {
    EVENTS.lock().unwrap().push(event);
}

/// The window handle the stand-in gives a toplevel or popup key.
fn window_of(key: usize) -> usize {
    0x7700_0000 + key
}

unsafe fn c_str(s: *const c_char) -> Option<String> {
    (!s.is_null()).then(|| unsafe { CStr::from_ptr(s) }.to_string_lossy().into_owned())
}

unsafe extern "C" fn create_window(
    _: *mut c_void,
    _: *mut Queue,
    toplevel: *mut c_void,
    w: i32,
    h: i32,
) {
    record(Native::Create {
        toplevel: toplevel as usize,
        width: w,
        height: h,
        title: unsafe { c_str(ffi::koan_toplevel_get_title(toplevel)) },
        pid: ffi::koan_toplevel_get_pid(toplevel),
    });
}

unsafe extern "C" fn destroy_window(_: *mut c_void, _: *mut Queue, window: *mut c_void) {
    record(Native::Destroy {
        window: window as usize,
    });
}

unsafe extern "C" fn set_title(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    title: *const c_char,
) {
    record(Native::Title {
        window: window as usize,
        title: unsafe { c_str(title) }.unwrap_or_default(),
    });
}

#[allow(clippy::too_many_arguments)]
unsafe extern "C" fn set_buffer(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    data: *mut c_void,
    width: i32,
    height: i32,
    stride: i32,
    _format: u32,
    scale: f32,
    acked_width: i32,
    acked_height: i32,
) {
    assert_eq!(stride, width * 4);
    let pixels =
        unsafe { std::slice::from_raw_parts(data.cast::<u32>(), (width * height) as usize) }
            .to_vec();
    unsafe { frame::release(data) };
    record(Native::Buffer {
        window: window as usize,
        width,
        height,
        scale,
        acked: (acked_width, acked_height),
        pixels,
    });
}

unsafe extern "C" fn set_visibility(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    visible: bool,
) {
    record(Native::Visible {
        window: window as usize,
        visible,
    });
}

unsafe extern "C" fn request_state(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    max: i32,
    fs: i32,
) {
    record(Native::State {
        window: window as usize,
        maximized: max,
        fullscreen: fs,
    });
}

#[allow(clippy::too_many_arguments)]
unsafe extern "C" fn create_popup(
    _: *mut c_void,
    _: *mut Queue,
    popup: *mut c_void,
    toplevel: *mut c_void,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
) {
    record(Native::Popup {
        popup: popup as usize,
        toplevel: toplevel as usize,
        x,
        y,
        width,
        height,
    });
}

fn callbacks() -> WindowCallbacks {
    WindowCallbacks {
        userdata: std::ptr::null_mut(),
        create_window: Some(create_window),
        destroy_window: Some(destroy_window),
        set_title: Some(set_title),
        set_size: None,
        set_buffer: Some(set_buffer),
        set_visibility: Some(set_visibility),
        request_state: Some(request_state),
        request_minimize: None,
        create_popup: Some(create_popup),
        move_popup: None,
        wake_app_server: None,
        set_dmabuf: None,
    }
}

/// What app_server sends to the Wayland thread.
fn send(type_: i32, fill: impl FnOnce(&mut Payload)) {
    let mut payload = Payload::zeroed();
    fill(&mut payload);
    let queue = server::queue().expect("server");
    // SAFETY: plain payloads without strings or frames.
    assert!(!unsafe { queue.push(type_, &payload, std::ptr::null_mut()) }.is_null());
}

// ---------------------------------------------------------------------------
// Server fixture
// ---------------------------------------------------------------------------

static SERIAL: Mutex<()> = Mutex::new(());
static RUNTIME_DIR: OnceLock<tempfile::TempDir> = OnceLock::new();

struct Fixture {
    _serial: MutexGuard<'static, ()>,
    handle: usize,
    socket: PathBuf,
    thread: Option<JoinHandle<()>>,
}

impl Fixture {
    fn new() -> Fixture {
        let serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let dir = RUNTIME_DIR.get_or_init(|| {
            let dir = tempfile::tempdir().unwrap();
            // SAFETY: set once, before any server thread exists, and only
            // this file's tests (serialized) read it.
            unsafe { std::env::set_var("XDG_RUNTIME_DIR", dir.path()) };
            dir
        });
        EVENTS.lock().unwrap().clear();
        let cbs = callbacks();
        unsafe {
            ffi::koan_adapter_set_window_callbacks(&cbs, std::ptr::null_mut(), std::ptr::null_mut())
        };
        assert!(ffi::koan_server_set_output_dimensions(
            1920, 1080, 60_000, 1.0
        ));
        let display = ffi::koan_server_create();
        assert!(!display.is_null());
        let name = ffi::koan_server_add_socket(display);
        assert!(!name.is_null());
        let socket = dir
            .path()
            .join(unsafe { CStr::from_ptr(name) }.to_str().unwrap());
        assert!(ffi::koan_server_start());
        let handle = display as usize;
        let thread = thread::spawn(move || ffi::koan_server_run(handle as *mut c_void));
        Fixture {
            _serial: serial,
            handle,
            socket,
            thread: Some(thread),
        }
    }

    fn client(&self) -> Client {
        Client::connect(&self.socket)
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        ffi::koan_server_terminate(self.handle as *mut c_void);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
        ffi::koan_server_destroy(self.handle as *mut c_void);
    }
}

/// Wait until the recorded native events satisfy `found`, dispatching the
/// client meanwhile.
fn wait_for<T>(
    client: &mut Client,
    what: &str,
    mut found: impl FnMut(&[Native]) -> Option<T>,
) -> T {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        client.roundtrip();
        if let Some(t) = found(&EVENTS.lock().unwrap()) {
            return t;
        }
        assert!(
            Instant::now() < deadline,
            "timed out waiting for {what}: {:#?}",
            summary()
        );
        thread::sleep(Duration::from_millis(5));
    }
}

/// Events without pixel data, for failure messages.
fn summary() -> Vec<String> {
    EVENTS
        .lock()
        .unwrap()
        .iter()
        .map(|e| match e {
            Native::Buffer {
                window,
                width,
                height,
                ..
            } => format!("Buffer {{ window: {window:#x}, {width}x{height} }}"),
            other => format!("{other:?}"),
        })
        .collect()
}

/// width, height, scale, acked size, pixels
type Shown = (i32, i32, f32, (i32, i32), Vec<u32>);

fn last_buffer(events: &[Native], of: usize) -> Option<Shown> {
    events.iter().rev().find_map(|e| match e {
        Native::Buffer {
            window,
            width,
            height,
            scale,
            acked,
            pixels,
        } if *window == of => Some((*width, *height, *scale, *acked, pixels.clone())),
        _ => None,
    })
}

/// app_server made the window for the toplevel mapped first.
fn ready_window(client: &mut Client) -> usize {
    let toplevel = wait_for(client, "CREATE_WINDOW", |events| {
        events.iter().find_map(|e| match e {
            Native::Create { toplevel, .. } => Some(*toplevel),
            _ => None,
        })
    });
    send(KOAN_CMD_WINDOW_READY, |p| {
        p.window_ready.toplevel = toplevel as *mut c_void;
        p.window_ready.window = window_of(toplevel) as *mut c_void;
    });
    toplevel
}

// ---------------------------------------------------------------------------
// The client
// ---------------------------------------------------------------------------

#[derive(Default)]
struct State {
    compositor: Option<WlCompositor>,
    subcompositor: Option<WlSubcompositor>,
    shm: Option<WlShm>,
    wm_base: Option<XdgWmBase>,
    seat: Option<WlSeat>,
    configure_serial: Option<u32>,
    toplevel_size: Option<(i32, i32)>,
    closed: bool,
    frames_done: u32,
    popup_configured: Option<(i32, i32, i32, i32)>,
    pointer: Vec<String>,
    keyboard: Vec<String>,
    /// The text of every wl_keyboard.keymap received, in order.
    keymaps: Vec<String>,
    preferred_scale: Option<i32>,
}

struct Client {
    _conn: Connection,
    queue: EventQueue<State>,
    qh: QueueHandle<State>,
    state: State,
}

impl Client {
    fn connect(socket: &PathBuf) -> Client {
        let stream = UnixStream::connect(socket).unwrap();
        let conn = Connection::from_socket(stream).unwrap();
        let (globals, queue) = registry_queue_init::<State>(&conn).unwrap();
        let qh = queue.handle();
        let mut state = State {
            compositor: Some(globals.bind(&qh, 1..=6, ()).unwrap()),
            subcompositor: Some(globals.bind(&qh, 1..=1, ()).unwrap()),
            shm: Some(globals.bind(&qh, 1..=1, ()).unwrap()),
            wm_base: Some(globals.bind(&qh, 1..=6, ()).unwrap()),
            seat: Some(globals.bind(&qh, 1..=7, ()).unwrap()),
            ..State::default()
        };
        let seat = state.seat.clone().unwrap();
        seat.get_pointer(&qh, ());
        seat.get_keyboard(&qh, ());
        let mut client = Client {
            _conn: conn,
            queue,
            qh,
            state: std::mem::take(&mut state),
        };
        client.roundtrip();
        client
    }

    fn roundtrip(&mut self) {
        self.queue.roundtrip(&mut self.state).unwrap();
    }

    fn surface(&self) -> WlSurface {
        self.state
            .compositor
            .as_ref()
            .unwrap()
            .create_surface(&self.qh, ())
    }

    /// A buffer of one color.
    fn buffer(&self, width: i32, height: i32, color: u32) -> WlBuffer {
        let mut file = tempfile::tempfile().unwrap();
        let bytes: Vec<u8> = std::iter::repeat_n(color.to_le_bytes(), (width * height) as usize)
            .flatten()
            .collect();
        file.write_all(&bytes).unwrap();
        let pool = self.state.shm.as_ref().unwrap().create_pool(
            file.as_fd(),
            bytes.len() as i32,
            &self.qh,
            (),
        );
        let buffer =
            pool.create_buffer(0, width, height, width * 4, Format::Argb8888, &self.qh, ());
        pool.destroy();
        buffer
    }

    /// A toplevel through its first configure.
    fn toplevel(&mut self, title: &str) -> (WlSurface, XdgSurface, XdgToplevel) {
        let surface = self.surface();
        let xdg = self
            .state
            .wm_base
            .as_ref()
            .unwrap()
            .get_xdg_surface(&surface, &self.qh, ());
        let toplevel = xdg.get_toplevel(&self.qh, ());
        toplevel.set_title(title.into());
        surface.commit();
        self.roundtrip();
        let serial = self
            .state
            .configure_serial
            .take()
            .expect("initial configure");
        xdg.ack_configure(serial);
        (surface, xdg, toplevel)
    }

    fn show(&mut self, surface: &WlSurface, width: i32, height: i32, color: u32) {
        surface.attach(Some(&self.buffer(width, height, color)), 0, 0);
        surface.damage_buffer(0, 0, width, height);
        surface.commit();
        self.roundtrip();
    }
}

impl Dispatch<WlRegistry, GlobalListContents> for State {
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

delegate_noop!(State: ignore WlCompositor);
delegate_noop!(State: ignore WlSubcompositor);
delegate_noop!(State: ignore WlSubsurface);
delegate_noop!(State: ignore WlShm);
delegate_noop!(State: ignore WlShmPool);
delegate_noop!(State: ignore WlBuffer);
delegate_noop!(State: ignore WlSeat);
delegate_noop!(State: ignore XdgPositioner);

impl Dispatch<WlSurface, ()> for State {
    fn event(
        state: &mut Self,
        _: &WlSurface,
        event: wl_surface::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let wl_surface::Event::PreferredBufferScale { factor } = event {
            state.preferred_scale = Some(factor);
        }
    }
}

impl Dispatch<WlCallback, ()> for State {
    fn event(
        state: &mut Self,
        _: &WlCallback,
        event: wl_callback::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let wl_callback::Event::Done { .. } = event {
            state.frames_done += 1;
        }
    }
}

impl Dispatch<XdgWmBase, ()> for State {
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

impl Dispatch<XdgSurface, ()> for State {
    fn event(
        state: &mut Self,
        _: &XdgSurface,
        event: xdg_surface::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let xdg_surface::Event::Configure { serial } = event {
            state.configure_serial = Some(serial);
        }
    }
}

impl Dispatch<XdgToplevel, ()> for State {
    fn event(
        state: &mut Self,
        _: &XdgToplevel,
        event: xdg_toplevel::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            xdg_toplevel::Event::Configure { width, height, .. } => {
                state.toplevel_size = Some((width, height))
            }
            xdg_toplevel::Event::Close => state.closed = true,
            _ => {}
        }
    }
}

impl Dispatch<XdgPopup, ()> for State {
    fn event(
        state: &mut Self,
        _: &XdgPopup,
        event: xdg_popup::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let xdg_popup::Event::Configure {
            x,
            y,
            width,
            height,
        } = event
        {
            state.popup_configured = Some((x, y, width, height));
        }
    }
}

impl Dispatch<WlPointer, ()> for State {
    fn event(
        state: &mut Self,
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
            } => state.pointer.push(format!("enter {surface_x} {surface_y}")),
            wl_pointer::Event::Motion {
                surface_x,
                surface_y,
                ..
            } => state
                .pointer
                .push(format!("motion {surface_x} {surface_y}")),
            wl_pointer::Event::Button {
                button, state: s, ..
            } => {
                let pressed = matches!(s, WEnum::Value(wl_pointer::ButtonState::Pressed));
                state.pointer.push(format!("button {button} {pressed}"))
            }
            wl_pointer::Event::Leave { .. } => state.pointer.push("leave".into()),
            _ => {}
        }
    }
}

impl Dispatch<WlKeyboard, ()> for State {
    fn event(
        state: &mut Self,
        _: &WlKeyboard,
        event: wl_keyboard::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        match event {
            wl_keyboard::Event::Enter { .. } => state.keyboard.push("enter".into()),
            wl_keyboard::Event::Keymap { fd, size, .. } => {
                use std::io::Read;
                let mut text = String::new();
                let _ = std::fs::File::from(fd)
                    .take(u64::from(size))
                    .read_to_string(&mut text);
                state.keymaps.push(text);
            }
            wl_keyboard::Event::Key { key, state: s, .. } => {
                let pressed = matches!(s, WEnum::Value(wl_keyboard::KeyState::Pressed));
                state.keyboard.push(format!("key {key} {pressed}"))
            }
            wl_keyboard::Event::Leave { .. } => state.keyboard.push("leave".into()),
            _ => {}
        }
    }
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[test]
fn toplevel_becomes_a_native_window_with_its_pixels() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("hello");
    // No buffer yet: no window.
    assert!(summary().is_empty(), "{:?}", summary());
    c.show(&surface, 100, 80, RED);

    let created = wait_for(&mut c, "CREATE_WINDOW", |events| events.first().cloned());
    let Native::Create {
        toplevel,
        width,
        height,
        title,
        pid,
    } = created
    else {
        panic!("{created:?}")
    };
    assert_eq!((width, height), (100, 80));
    assert_eq!(title.as_deref(), Some("hello"));
    assert_eq!(pid, std::process::id() as i32);
    // The frame waits for the window.
    assert!(last_buffer(&EVENTS.lock().unwrap(), window_of(toplevel)).is_none());

    ready_window(&mut c);
    let window = window_of(toplevel);
    let (w, h, scale, acked, pixels) = wait_for(&mut c, "SET_BUFFER", |e| last_buffer(e, window));
    assert_eq!((w, h, scale, acked), (100, 80, 1.0, (0, 0)));
    assert!(pixels.iter().all(|&p| p == RED));
    let events = EVENTS.lock().unwrap().clone();
    assert!(events.contains(&Native::Title {
        window,
        title: "hello".into()
    }));
    assert!(events.contains(&Native::Visible {
        window,
        visible: true
    }));
}

#[test]
fn subsurfaces_are_composed_into_the_frame() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("tree");
    let child = c.surface();
    let sub = c
        .state
        .subcompositor
        .as_ref()
        .unwrap()
        .get_subsurface(&child, &surface, &c.qh, ());
    sub.set_position(10, 10);
    child.attach(Some(&c.buffer(20, 20, BLUE)), 0, 0);
    child.commit();
    c.show(&surface, 100, 80, RED);
    let window = window_of(ready_window(&mut c));
    let (w, _, _, _, pixels) = wait_for(&mut c, "SET_BUFFER", |e| last_buffer(e, window));
    let at = |x: i32, y: i32| pixels[(y * w + x) as usize];
    assert_eq!(at(5, 5), RED);
    assert_eq!(at(15, 15), BLUE);
    assert_eq!(at(29, 29), BLUE);
    assert_eq!(at(30, 30), RED);
}

#[test]
fn frame_callbacks_are_answered() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("frames");
    surface.frame(&c.qh, ());
    c.show(&surface, 50, 50, RED);
    let deadline = Instant::now() + Duration::from_secs(2);
    while c.state.frames_done == 0 {
        assert!(Instant::now() < deadline, "no frame done");
        thread::sleep(Duration::from_millis(5));
        c.roundtrip();
    }
}

#[test]
fn input_from_app_server_reaches_the_client() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("input");
    c.show(&surface, 100, 80, RED);
    let toplevel = ready_window(&mut c) as *mut c_void;

    send(KOAN_CMD_POINTER_MOTION, |p| {
        p.pointer_motion.toplevel = toplevel;
        p.pointer_motion.x = 30.0;
        p.pointer_motion.y = 40.0;
    });
    send(KOAN_CMD_POINTER_BUTTON, |p| {
        p.pointer_button.toplevel = toplevel;
        p.pointer_button.button = 0x110; // BTN_LEFT
        p.pointer_button.pressed = 1;
    });
    send(KOAN_CMD_KEYBOARD_FOCUS, |p| {
        p.keyboard_focus.toplevel = toplevel;
        p.keyboard_focus.focused = 1;
    });
    send(KOAN_CMD_KEYBOARD_KEY, |p| {
        p.keyboard_key.toplevel = toplevel;
        p.keyboard_key.key = 30; // KEY_A
        p.keyboard_key.pressed = 1;
    });
    let deadline = Instant::now() + Duration::from_secs(2);
    while c.state.keyboard.len() < 2 || c.state.pointer.len() < 2 {
        assert!(
            Instant::now() < deadline,
            "{:?} {:?}",
            c.state.pointer,
            c.state.keyboard
        );
        thread::sleep(Duration::from_millis(5));
        c.roundtrip();
    }
    assert_eq!(c.state.pointer[0], "enter 30 40");
    assert!(c.state.pointer.contains(&"button 272 true".to_string()));
    assert_eq!(c.state.keyboard, ["enter", "key 30 true"]);
}

#[test]
fn app_server_closes_and_configures() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, xdg, _toplevel) = c.toplevel("configure");
    c.show(&surface, 100, 80, RED);
    let key = ready_window(&mut c);
    let window = window_of(key);

    send(KOAN_CMD_TOPLEVEL_CONFIGURE, |p| {
        p.toplevel_configure.toplevel = key as *mut c_void;
        p.toplevel_configure.width = 300;
        p.toplevel_configure.height = 200;
        p.toplevel_configure.maximized = -1;
        p.toplevel_configure.activated = 1;
        p.toplevel_configure.fullscreen = KOAN_STATE_KEEP;
    });
    let deadline = Instant::now() + Duration::from_secs(2);
    while c.state.toplevel_size != Some((300, 200)) {
        assert!(Instant::now() < deadline, "{:?}", c.state.toplevel_size);
        thread::sleep(Duration::from_millis(5));
        c.roundtrip();
    }
    // The client answers with a frame of that size; app_server learns
    // which configure it answers.
    xdg.ack_configure(c.state.configure_serial.take().unwrap());
    c.show(&surface, 300, 200, BLUE);
    let (w, h, _, acked, _) = wait_for(&mut c, "300x200 frame", |e| {
        last_buffer(e, window).filter(|b| b.0 == 300)
    });
    assert_eq!((w, h, acked), (300, 200, (300, 200)));

    send(KOAN_CMD_TOPLEVEL_CLOSE, |p| {
        p.toplevel_close.toplevel = key as *mut c_void
    });
    let deadline = Instant::now() + Duration::from_secs(2);
    while !c.state.closed {
        assert!(Instant::now() < deadline, "no close");
        thread::sleep(Duration::from_millis(5));
        c.roundtrip();
    }
}

#[test]
fn state_requests_go_to_app_server() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, toplevel) = c.toplevel("state");
    c.show(&surface, 100, 80, RED);
    let window = window_of(ready_window(&mut c));
    toplevel.set_maximized();
    c.roundtrip();
    wait_for(&mut c, "request_state", |events| {
        events
            .contains(&Native::State {
                window,
                maximized: 1,
                fullscreen: -1,
            })
            .then_some(())
    });
}

#[test]
fn popups_become_native_windows() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, xdg, _toplevel) = c.toplevel("menu owner");
    c.show(&surface, 100, 80, RED);
    let toplevel = ready_window(&mut c);

    let positioner = c
        .state
        .wm_base
        .as_ref()
        .unwrap()
        .create_positioner(&c.qh, ());
    positioner.set_size(50, 30);
    positioner.set_anchor_rect(10, 20, 1, 1);
    positioner.set_anchor(Anchor::TopLeft);
    positioner.set_gravity(Gravity::BottomRight);
    let popup_surface = c.surface();
    let popup_xdg = c
        .state
        .wm_base
        .as_ref()
        .unwrap()
        .get_xdg_surface(&popup_surface, &c.qh, ());
    let _popup = popup_xdg.get_popup(Some(&xdg), &positioner, &c.qh, ());
    popup_surface.commit();
    c.roundtrip();
    assert_eq!(c.state.popup_configured, Some((10, 20, 50, 30)));
    popup_xdg.ack_configure(c.state.configure_serial.take().unwrap());
    c.show(&popup_surface, 50, 30, BLUE);

    let (popup, x, y, w, h) = wait_for(&mut c, "CREATE_POPUP", |events| {
        events.iter().find_map(|e| match e {
            Native::Popup {
                popup,
                toplevel: t,
                x,
                y,
                width,
                height,
            } if *t == toplevel => Some((*popup, *x, *y, *width, *height)),
            _ => None,
        })
    });
    assert_eq!((x, y, w, h), (10, 20, 50, 30));
    send(KOAN_CMD_POPUP_READY, |p| {
        p.popup_ready.popup = popup as *mut c_void;
        p.popup_ready.window = window_of(popup) as *mut c_void;
    });
    let (_, _, _, _, pixels) =
        wait_for(&mut c, "popup frame", |e| last_buffer(e, window_of(popup)));
    assert!(pixels.iter().all(|&p| p == BLUE));

    popup_surface.attach(None, 0, 0);
    popup_surface.commit();
    wait_for(&mut c, "popup window destroyed", |events| {
        events
            .contains(&Native::Destroy {
                window: window_of(popup),
            })
            .then_some(())
    });
}

#[test]
fn output_scale_reaches_clients_and_frames() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("scale");
    c.show(&surface, 100, 80, RED);
    let window = window_of(ready_window(&mut c));
    wait_for(&mut c, "1x frame", |e| last_buffer(e, window));

    send(KOAN_CMD_OUTPUT_MODE, |p| {
        p.output_mode.width = 3840;
        p.output_mode.height = 2160;
        p.output_mode.refresh_mhz = 60_000;
        p.output_mode.scale = 2.0;
    });
    let (w, h, scale, _, pixels) = wait_for(&mut c, "2x frame", |e| {
        last_buffer(e, window).filter(|b| b.2 == 2.0)
    });
    assert_eq!((w, h), (200, 160));
    let off: Vec<(usize, u32)> = pixels
        .iter()
        .copied()
        .enumerate()
        .filter(|&(_, p)| p != RED)
        .take(8)
        .collect();
    assert!(
        off.is_empty(),
        "{} not red, first {off:x?}",
        pixels.iter().filter(|&&p| p != RED).count()
    );
    assert_eq!(scale, 2.0);
    // The frame reaches app_server inside the server's dispatch; the
    // client's events are flushed after it.
    c.roundtrip();
    assert_eq!(c.state.preferred_scale, Some(2));
    assert_eq!(ffi::koan_server_output_scale(), 2);
}

#[test]
fn disconnect_destroys_the_window_and_the_server_goes_on() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("short-lived");
    c.show(&surface, 40, 40, RED);
    let window = window_of(ready_window(&mut c));
    wait_for(&mut c, "frame", |e| last_buffer(e, window));
    drop(c);

    let mut other = fx.client();
    wait_for(&mut other, "DESTROY_WINDOW", |events| {
        events.contains(&Native::Destroy { window }).then_some(())
    });
    let (surface, _xdg, _toplevel) = other.toplevel("next");
    other.show(&surface, 30, 30, BLUE);
    wait_for(&mut other, "second CREATE_WINDOW", |events| {
        events
            .iter()
            .filter(|e| matches!(e, Native::Create { .. }))
            .nth(1)
            .cloned()
    });
}

#[test]
fn keyboard_layout_changes_reach_connected_clients() {
    let fx = Fixture::new();
    let mut c = fx.client();
    let (surface, _xdg, _toplevel) = c.toplevel("keys");
    c.show(&surface, 40, 40, RED);
    ready_window(&mut c);
    let first = c.state.keymaps.len();
    assert!(first >= 1, "no keymap on binding the keyboard");

    let layout = c"de".to_owned();
    let variant = c"nodeadkeys".to_owned();
    send(KOAN_CMD_KEYBOARD_LAYOUT, |p| {
        p.keyboard_layout.layout = layout.as_ptr().cast_mut();
        p.keyboard_layout.variant = variant.as_ptr().cast_mut();
    });
    let deadline = Instant::now() + Duration::from_secs(2);
    while c.state.keymaps.len() == first {
        assert!(Instant::now() < deadline, "no new keymap");
        thread::sleep(Duration::from_millis(5));
        c.roundtrip();
    }
    let keymap = c.state.keymaps.last().unwrap();
    assert!(
        keymap.contains("de(nodeadkeys)"),
        "not the German layout: {}",
        keymap
            .lines()
            .find(|l| l.contains("xkb_symbols"))
            .unwrap_or("")
    );
}
