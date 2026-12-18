//! A stand-in for app_server, to run real Wayland programs against the
//! server outside the OS: it answers every window and popup at once,
//! gives new windows the keyboard, and prints what app_server would be
//! asked to do. With KOAN_HOST_FRAMES=<dir>, each window's latest frame is
//! written there as a PAM image (RGB_ALPHA).
//!
//!     cargo run --example koan_host
//!     WAYLAND_DISPLAY=<printed socket> GDK_BACKEND=wayland gnome-calculator

use std::{
    ffi::{CStr, c_char, c_void},
    io::Write,
    path::PathBuf,
};

use smithay_koan::{
    ffi::{self, WindowCallbacks},
    frame,
    queue::{
        KOAN_CMD_KEYBOARD_FOCUS, KOAN_CMD_POPUP_READY, KOAN_CMD_TOPLEVEL_CONFIGURE,
        KOAN_CMD_WINDOW_READY, KOAN_STATE_KEEP, Payload, Queue,
    },
    server,
};

fn send(type_: i32, fill: impl FnOnce(&mut Payload)) {
    let mut payload = Payload::zeroed();
    fill(&mut payload);
    if let Some(queue) = server::queue() {
        // SAFETY: plain payloads without strings or frames.
        unsafe { queue.push(type_, &payload, std::ptr::null_mut()) };
    }
}

/// The window handle given to a key: the key itself.
unsafe extern "C" fn create_window(
    _: *mut c_void,
    _: *mut Queue,
    toplevel: *mut c_void,
    w: i32,
    h: i32,
) {
    let title = unsafe { text(ffi::koan_toplevel_get_title(toplevel)) };
    let app_id = unsafe { text(ffi::koan_toplevel_get_app_id(toplevel)) };
    let pid = ffi::koan_toplevel_get_pid(toplevel);
    println!("CREATE_WINDOW {toplevel:p} {w}x{h} title={title:?} app_id={app_id:?} pid={pid}");
    send(KOAN_CMD_WINDOW_READY, |p| {
        p.window_ready.toplevel = toplevel;
        p.window_ready.window = toplevel;
    });
    send(KOAN_CMD_TOPLEVEL_CONFIGURE, |p| {
        p.toplevel_configure.toplevel = toplevel;
        p.toplevel_configure.maximized = -1;
        p.toplevel_configure.activated = 1;
        p.toplevel_configure.fullscreen = KOAN_STATE_KEEP;
    });
    send(KOAN_CMD_KEYBOARD_FOCUS, |p| {
        p.keyboard_focus.toplevel = toplevel;
        p.keyboard_focus.focused = 1;
    });
}

unsafe fn text(s: *const c_char) -> String {
    if s.is_null() {
        String::new()
    } else {
        unsafe { CStr::from_ptr(s) }.to_string_lossy().into_owned()
    }
}

unsafe extern "C" fn destroy_window(_: *mut c_void, _: *mut Queue, window: *mut c_void) {
    println!("DESTROY_WINDOW {window:p}");
}

unsafe extern "C" fn set_title(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    title: *const c_char,
) {
    println!("SET_TITLE {window:p} {:?}", unsafe { text(title) });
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
    let pixels =
        unsafe { std::slice::from_raw_parts(data.cast::<u8>(), (stride * height) as usize) };
    let opaque = pixels
        .as_chunks::<4>()
        .0
        .iter()
        .filter(|p| p[3] != 0)
        .count();
    println!(
        "SET_BUFFER {window:p} {width}x{height} x{scale} acked {acked_width}x{acked_height}, {opaque} visible pixels"
    );
    if let Some(dir) = std::env::var_os("KOAN_HOST_FRAMES") {
        let path = PathBuf::from(dir).join(format!("{:x}.pam", window as usize));
        if let Err(err) = write_pam(&path, pixels, width, height, stride) {
            eprintln!("koan_host: {}: {err}", path.display());
        }
    }
    unsafe { frame::release(data) };
}

/// Premultiplied BGRA (ARGB8888 little-endian) to straight RGBA.
fn write_pam(
    path: &PathBuf,
    pixels: &[u8],
    width: i32,
    height: i32,
    stride: i32,
) -> std::io::Result<()> {
    let mut out = Vec::with_capacity((width * height * 4) as usize + 80);
    write!(
        out,
        "P7\nWIDTH {width}\nHEIGHT {height}\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n"
    )?;
    for row in pixels.chunks_exact(stride as usize).take(height as usize) {
        for px in row.as_chunks::<4>().0.iter().take(width as usize) {
            let (b, g, r, a) = (px[0], px[1], px[2], px[3]);
            let un = |c: u8| {
                if a == 0 {
                    0
                } else {
                    (u16::from(c) * 255 / u16::from(a)).min(255) as u8
                }
            };
            out.extend_from_slice(&[un(r), un(g), un(b), a]);
        }
    }
    std::fs::write(path, out)
}

unsafe extern "C" fn set_visibility(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    visible: bool,
) {
    println!("SET_VISIBILITY {window:p} {visible}");
}

unsafe extern "C" fn request_state(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    max: i32,
    fs: i32,
) {
    println!("REQUEST_STATE {window:p} maximized={max} fullscreen={fs}");
}

#[allow(clippy::too_many_arguments)]
unsafe extern "C" fn create_popup(
    _: *mut c_void,
    _: *mut Queue,
    popup: *mut c_void,
    toplevel: *mut c_void,
    x: i32,
    y: i32,
    w: i32,
    h: i32,
) {
    println!("CREATE_POPUP {popup:p} of {toplevel:p} at {x},{y} {w}x{h}");
    send(KOAN_CMD_POPUP_READY, |p| {
        p.popup_ready.popup = popup;
        p.popup_ready.window = popup;
    });
}

unsafe extern "C" fn move_popup(
    _: *mut c_void,
    _: *mut Queue,
    window: *mut c_void,
    x: i32,
    y: i32,
) {
    println!("MOVE_POPUP {window:p} to {x},{y}");
}

fn main() {
    let callbacks = WindowCallbacks {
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
        move_popup: Some(move_popup),
        wake_app_server: None,
        set_dmabuf: None,
    };
    // SAFETY: a valid table, before the server runs.
    unsafe {
        ffi::koan_adapter_set_window_callbacks(
            &callbacks,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        )
    };
    let scale: f32 = std::env::var("KOAN_HOST_SCALE")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(1.0);
    ffi::koan_server_set_output_dimensions(1920, 1080, 60_000, scale);
    let display = ffi::koan_server_create();
    assert!(!display.is_null(), "no server");
    let name = ffi::koan_server_add_socket(display);
    assert!(!name.is_null(), "no socket (is XDG_RUNTIME_DIR set?)");
    // SAFETY: the server returned a C string it keeps.
    println!(
        "WAYLAND_DISPLAY={}",
        unsafe { CStr::from_ptr(name) }.to_string_lossy()
    );
    let _ = std::io::stdout().flush();
    ffi::koan_server_run(display);
    ffi::koan_server_destroy(display);
}
