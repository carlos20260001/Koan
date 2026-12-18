//! The C interface (`include/koan_*.h`): every `extern "C"` function, and
//! nothing else. Each one checks its pointers and calls the Rust side.
//!
//! Calls into app_server (the window callbacks) are here too, behind safe
//! methods of [`NativeSide`].

use std::{
    ffi::{CString, c_char, c_int, c_void},
    os::fd::IntoRawFd,
    ptr,
    sync::Mutex,
};

use crate::{
    adapter::{INFO, Key},
    compose::{DRM_FORMAT_ARGB8888, DmabufFrame, Frame},
    frame::{self, Stats},
    queue::{Command, Payload, Queue},
    server,
};

// ---------------------------------------------------------------------------
// koan_adapter.h: app_server's callbacks
// ---------------------------------------------------------------------------

type Ud = *mut c_void;
type Q = *mut Queue;

/// `struct koan_window_callbacks`
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowCallbacks {
    pub userdata: Ud,
    pub create_window: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, i32, i32)>,
    pub destroy_window: Option<unsafe extern "C" fn(Ud, Q, *mut c_void)>,
    pub set_title: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, *const c_char)>,
    pub set_size: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, i32, i32)>,
    #[allow(clippy::type_complexity)]
    pub set_buffer: Option<
        unsafe extern "C" fn(Ud, Q, *mut c_void, *mut c_void, i32, i32, i32, u32, f32, i32, i32),
    >,
    pub set_visibility: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, bool)>,
    pub request_state: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, i32, i32)>,
    pub request_minimize: Option<unsafe extern "C" fn(Ud, Q, *mut c_void)>,
    pub create_popup:
        Option<unsafe extern "C" fn(Ud, Q, *mut c_void, *mut c_void, i32, i32, i32, i32)>,
    pub move_popup: Option<unsafe extern "C" fn(Ud, Q, *mut c_void, i32, i32)>,
    pub wake_app_server: Option<unsafe extern "C" fn(Ud)>,
    /// fd (owned by the receiver), width, height, stride, offset, format,
    /// scale, acked width and height, buffer id (koan_adapter.h).
    #[allow(clippy::type_complexity)]
    pub set_dmabuf: Option<
        unsafe extern "C" fn(Ud, Q, *mut c_void, i32, i32, i32, i32, u32, u32, f32, i32, i32, u64),
    >,
}

#[derive(Clone, Copy)]
struct Registered {
    callbacks: WindowCallbacks,
    userdata: Ud,
    /// Null: the server's queue.
    queue: Q,
}

// SAFETY: app_server's pointers, only passed back to app_server.
unsafe impl Send for Registered {}

static NATIVE: Mutex<Option<Registered>> = Mutex::new(None);

/// A window handle app_server gave (toplevel or popup window). Opaque:
/// only passed back to app_server.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NativeWindow(pub *mut c_void);

impl NativeWindow {
    /// None for app_server's null (no window).
    pub fn new(ptr: *mut c_void) -> Option<NativeWindow> {
        (!ptr.is_null()).then_some(NativeWindow(ptr))
    }
}

/// app_server's side as the adapter sees it: each method calls a callback
/// if app_server set it. Copied out of the registration, so no lock is
/// held while app_server runs.
#[derive(Clone, Copy)]
pub struct NativeSide(Option<Registered>);

pub fn native() -> NativeSide {
    NativeSide(*NATIVE.lock().unwrap())
}

impl NativeSide {
    fn parts(&self) -> Option<(WindowCallbacks, Ud, Q)> {
        let r = self.0?;
        let queue = if r.queue.is_null() {
            server::queue_ptr()
        } else {
            r.queue
        };
        Some((r.callbacks, r.userdata, queue))
    }

    pub fn create_window(&self, toplevel: Key, width: i32, height: i32) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.create_window
        {
            // SAFETY: app_server's callback with the arguments its header
            // declares; the key stands for the toplevel.
            unsafe { f(ud, q, toplevel as *mut c_void, width, height) }
        }
    }

    pub fn destroy_window(&self, NativeWindow(window): NativeWindow) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.destroy_window
        {
            // SAFETY: as above.
            unsafe { f(ud, q, window) }
        }
    }

    pub fn set_title(&self, NativeWindow(window): NativeWindow, title: &str) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.set_title
        {
            let title = CString::new(title.replace('\0', "")).unwrap_or_default();
            // SAFETY: as above; the string lives through the call.
            unsafe { f(ud, q, window, title.as_ptr()) }
        }
    }

    /// `Err` gives the frame back when app_server takes no dmabuf frames.
    pub fn set_dmabuf(
        &self,
        NativeWindow(window): NativeWindow,
        frame: DmabufFrame,
        acked: (i32, i32),
    ) -> Result<(), DmabufFrame> {
        let Some((cb, ud, q)) = self.parts() else {
            return Err(frame);
        };
        let Some(f) = cb.set_dmabuf else {
            return Err(frame);
        };
        let DmabufFrame {
            id,
            fd,
            width,
            height,
            stride,
            offset,
            format,
            scale,
        } = frame;
        // SAFETY: as above; app_server owns the descriptor from here on.
        unsafe {
            f(
                ud,
                q,
                window,
                fd.into_raw_fd(),
                width,
                height,
                stride,
                offset,
                format,
                scale,
                acked.0,
                acked.1,
                id,
            )
        };
        Ok(())
    }

    pub fn set_buffer(&self, NativeWindow(window): NativeWindow, frame: Frame, acked: (i32, i32)) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.set_buffer
        {
            let Frame {
                buf,
                width,
                height,
                stride,
                scale,
            } = frame;
            // SAFETY: as above; app_server owns the buffer from here on.
            unsafe {
                f(
                    ud,
                    q,
                    window,
                    buf.into_raw(),
                    width,
                    height,
                    stride,
                    DRM_FORMAT_ARGB8888,
                    scale,
                    acked.0,
                    acked.1,
                )
            }
        }
    }

    pub fn set_visibility(&self, NativeWindow(window): NativeWindow, visible: bool) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.set_visibility
        {
            // SAFETY: as above.
            unsafe { f(ud, q, window, visible) }
        }
    }

    pub fn has_request_state(&self) -> bool {
        self.0.is_some_and(|r| r.callbacks.request_state.is_some())
    }

    pub fn request_state(
        &self,
        NativeWindow(window): NativeWindow,
        maximized: i32,
        fullscreen: i32,
    ) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.request_state
        {
            // SAFETY: as above.
            unsafe { f(ud, q, window, maximized, fullscreen) }
        }
    }

    pub fn request_minimize(&self, NativeWindow(window): NativeWindow) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.request_minimize
        {
            // SAFETY: as above.
            unsafe { f(ud, q, window) }
        }
    }

    pub fn has_create_popup(&self) -> bool {
        self.0.is_some_and(|r| r.callbacks.create_popup.is_some())
    }

    pub fn create_popup(&self, popup: Key, toplevel: Key, x: i32, y: i32, width: i32, height: i32) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.create_popup
        {
            // SAFETY: as above.
            unsafe {
                f(
                    ud,
                    q,
                    popup as *mut c_void,
                    toplevel as *mut c_void,
                    x,
                    y,
                    width,
                    height,
                )
            }
        }
    }

    pub fn move_popup(&self, NativeWindow(window): NativeWindow, x: i32, y: i32) {
        if let Some((cb, ud, q)) = self.parts()
            && let Some(f) = cb.move_popup
        {
            // SAFETY: as above.
            unsafe { f(ud, q, window, x, y) }
        }
    }
}

/// # Safety
/// `cb` is null or a valid callback table.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_adapter_set_window_callbacks(
    cb: *const WindowCallbacks,
    queue: *mut Queue,
    userdata: *mut c_void,
) {
    // SAFETY: caller's contract.
    let registered = unsafe { cb.as_ref() }.map(|cb| Registered {
        callbacks: *cb,
        userdata,
        queue,
    });
    *NATIVE.lock().unwrap() = registered;
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_adapter_drain_commands() -> c_int {
    server::drain_commands()
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_adapter_get_wake_fd() -> c_int {
    server::queue().map_or(-1, |q| q.wake_fd())
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_adapter_queue() -> *mut Queue {
    server::queue_ptr()
}

// ---------------------------------------------------------------------------
// koan_server.h
// ---------------------------------------------------------------------------

/// `struct wl_display *` of the C interface: an opaque handle.
pub type Display = c_void;

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_create() -> *mut Display {
    server::create().map_or(ptr::null_mut(), |h| h as *mut Display)
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_add_socket(display: *mut Display) -> *const c_char {
    server::add_socket(display as usize).unwrap_or(ptr::null())
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_start() -> bool {
    server::exists()
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_get_fd(display: *mut Display) -> c_int {
    server::event_fd(display as usize)
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_dispatch(display: *mut Display, timeout_ms: c_int) -> bool {
    server::dispatch(display as usize, timeout_ms)
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_run(display: *mut Display) {
    server::run(display as usize);
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_terminate(display: *mut Display) {
    server::terminate(display as usize);
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_set_output_dimensions(
    width: i32,
    height: i32,
    refresh_mhz: i32,
    scale: f32,
) -> bool {
    server::set_output_mode(crate::backend::OutputMode {
        width,
        height,
        refresh_mhz,
        scale,
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_output_scale() -> i32 {
    crate::backend::mode().integer_scale()
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_output_scale_exact() -> f32 {
    crate::backend::mode().exact_scale() as f32
}

fn info_str(
    toplevel: *mut c_void,
    pick: impl Fn(&crate::adapter::ToplevelInfo) -> Option<&CString>,
) -> *const c_char {
    INFO.with_borrow(|info| {
        info.get(&(toplevel as Key))
            .and_then(&pick)
            .map_or(ptr::null(), |s| s.as_ptr())
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_toplevel_get_title(toplevel: *mut c_void) -> *const c_char {
    info_str(toplevel, |i| i.title.as_ref())
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_toplevel_get_app_id(toplevel: *mut c_void) -> *const c_char {
    info_str(toplevel, |i| i.app_id.as_ref())
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_toplevel_get_pid(toplevel: *mut c_void) -> libc::pid_t {
    INFO.with_borrow(|info| info.get(&(toplevel as Key)).map_or(0, |i| i.pid))
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_server_destroy(display: *mut Display) {
    server::destroy(display as usize);
}

// ---------------------------------------------------------------------------
// koan_queue.h
// ---------------------------------------------------------------------------

#[unsafe(no_mangle)]
pub extern "C" fn koan_queue_create() -> *mut Queue {
    match Queue::new() {
        Ok(queue) => Box::into_raw(Box::new(queue)),
        Err(err) => {
            log::error!("koan_queue: cannot create the wake pipe: {err}");
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `queue` is null or from `koan_queue_create()`, destroyed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_destroy(queue: *mut Queue) {
    if !queue.is_null() {
        // SAFETY: caller's contract.
        drop(unsafe { Box::from_raw(queue) });
    }
}

/// # Safety
/// `queue` is null or live; `payload` is null or a payload of `type_`
/// (see `Queue::push`).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_push(
    queue: *mut Queue,
    type_: c_int,
    payload: *const Payload,
    completion_sem: *mut libc::sem_t,
) -> *mut Command {
    // SAFETY: caller's contract.
    let (Some(queue), Some(payload)) = (unsafe { queue.as_ref() }, unsafe { payload.as_ref() })
    else {
        return ptr::null_mut();
    };
    // SAFETY: caller's contract.
    unsafe { queue.push(type_, payload, completion_sem) }
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_get_wake_fd(queue: *mut Queue) -> c_int {
    // SAFETY: caller's contract.
    unsafe { queue.as_ref() }.map_or(-1, Queue::wake_fd)
}

/// `int (*processor)(struct koan_command *, void *)`
pub type Processor = unsafe extern "C" fn(cmd: *mut Command, userdata: *mut c_void) -> c_int;

/// # Safety
/// `queue` is null or live; the processor must not free the command or
/// its payload.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_drain_direction(
    queue: *mut Queue,
    direction: c_int,
    processor: Option<Processor>,
    userdata: *mut c_void,
) -> c_int {
    // SAFETY: caller's contract.
    let (Some(queue), Some(processor)) = (unsafe { queue.as_ref() }, processor) else {
        return -1;
    };
    // SAFETY: the processor gets a live command for the duration of the
    // call, as the header promises.
    queue.drain(direction, |cmd| unsafe { processor(cmd, userdata) })
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_wake(queue: *mut Queue) -> c_int {
    // SAFETY: caller's contract.
    match unsafe { queue.as_ref() }.map(Queue::wake) {
        Some(Ok(())) => 0,
        Some(Err(err)) => {
            log::error!("koan_queue: failed to write the wake pipe: {err}");
            -1
        }
        None => -1,
    }
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_shutdown(queue: *mut Queue) {
    // SAFETY: caller's contract.
    unsafe { koan_queue_wake(queue) };
}

// ---------------------------------------------------------------------------
// koan_frame.h
// ---------------------------------------------------------------------------

#[unsafe(no_mangle)]
pub extern "C" fn koan_frame_alloc(size: usize) -> *mut c_void {
    frame::alloc(size)
}

/// # Safety
/// `frame` is null or from `koan_frame_alloc()` and not released yet.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_frame_release(frame: *mut c_void) {
    // SAFETY: caller's contract.
    unsafe { frame::release(frame) }
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_frame_trim() {
    frame::trim();
}

/// # Safety
/// `stats` is null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_frame_get_stats(stats: *mut Stats) {
    // SAFETY: caller's contract.
    if let Some(stats) = unsafe { stats.as_mut() } {
        *stats = frame::stats();
    }
}
