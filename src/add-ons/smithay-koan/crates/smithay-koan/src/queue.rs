//! The command queue between the Wayland thread and app_server
//! (`include/koan_queue.h`).
//!
//! Every `#[repr(C)]` type here has the layout of the header, which is
//! wlroots-koan's: app_server's bridge fills and reads these structures
//! itself. Strings in payloads are copied with the C allocator because the
//! bridge frees its own copies with `free()`. Commands are owned by the
//! queue from push until their drain returns.

use std::{
    collections::VecDeque,
    ffi::{c_char, c_int, c_void},
    io,
    os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd},
    ptr,
    sync::Mutex,
};

use crate::frame;

// enum koan_cmd_type
pub const KOAN_CMD_CREATE_WINDOW: c_int = 0;
pub const KOAN_CMD_DESTROY_WINDOW: c_int = 1;
pub const KOAN_CMD_SET_TITLE: c_int = 2;
pub const KOAN_CMD_SET_SIZE: c_int = 3;
pub const KOAN_CMD_SET_BUFFER: c_int = 4;
pub const KOAN_CMD_SET_VISIBILITY: c_int = 5;
pub const KOAN_CMD_POINTER_MOTION: c_int = 6;
pub const KOAN_CMD_POINTER_BUTTON: c_int = 7;
pub const KOAN_CMD_POINTER_AXIS: c_int = 8;
pub const KOAN_CMD_KEYBOARD_KEY: c_int = 9;
pub const KOAN_CMD_KEYBOARD_MODIFIERS: c_int = 10;
pub const KOAN_CMD_KEYBOARD_FOCUS: c_int = 11;
pub const KOAN_CMD_WINDOW_READY: c_int = 12;
pub const KOAN_CMD_TOPLEVEL_CLOSE: c_int = 13;
pub const KOAN_CMD_TOPLEVEL_CONFIGURE: c_int = 14;
pub const KOAN_CMD_NATIVE_ACTION: c_int = 15;
pub const KOAN_CMD_TEST_PLACE: c_int = 16;
pub const KOAN_CMD_TEST_POINTER: c_int = 17;
pub const KOAN_CMD_TEST_FENCE: c_int = 18;
pub const KOAN_CMD_TEST_FENCE_BEGIN: c_int = 19;
pub const KOAN_CMD_TEST_FENCE_PART: c_int = 20;
pub const KOAN_CMD_CREATE_POPUP: c_int = 21;
pub const KOAN_CMD_MOVE_POPUP: c_int = 22;
pub const KOAN_CMD_POPUP_READY: c_int = 23;
pub const KOAN_CMD_DISMISS_POPUPS: c_int = 24;
pub const KOAN_CMD_OUTPUT_MODE: c_int = 25;
pub const KOAN_CMD_KEYBOARD_LAYOUT: c_int = 26;
pub const KOAN_CMD_BUFFER_RELEASED: c_int = 27;

// enum koan_queue_direction
pub const KOAN_QUEUE_TO_APP_SERVER: c_int = 0;
pub const KOAN_QUEUE_TO_WAYLAND: c_int = 1;

// enum koan_state_change
pub const KOAN_STATE_KEEP: i32 = 0;
pub const KOAN_STATE_ENTER: i32 = 1;
pub const KOAN_STATE_LEAVE: i32 = 2;

// enum koan_native_action
pub const KOAN_NATIVE_MINIMIZE: i32 = 0;
pub const KOAN_NATIVE_ZOOM: i32 = 1;
pub const KOAN_NATIVE_SET_MAXIMIZED: i32 = 2;
pub const KOAN_NATIVE_SET_FULLSCREEN: i32 = 3;
pub const KOAN_NATIVE_FOLLOW_POPUPS: i32 = 4;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CreateWindow {
    pub toplevel: *mut c_void,
    pub width: i32,
    pub height: i32,
    pub title: *mut c_char,
    pub app_id: *mut c_char,
    pub pid: i32,
    pub window_out: *mut c_void,
    pub done: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct DestroyWindow {
    pub window: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SetTitle {
    pub window: *mut c_void,
    pub title: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SetSize {
    pub window: *mut c_void,
    pub width: i32,
    pub height: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SetBuffer {
    pub window: *mut c_void,
    pub data: *mut c_void,
    pub width: i32,
    pub height: i32,
    pub stride: i32,
    pub format: u32,
    pub scale: f32,
    pub acked_width: i32,
    pub acked_height: i32,
    /// A client's dmabuf shown as is instead of `data`: only meaningful
    /// when `data` is null; -1 for none. The queue owns it (koan_queue.h).
    pub dmabuf_fd: i32,
    pub dmabuf_offset: u32,
    /// The client buffer, for `KOAN_CMD_BUFFER_RELEASED`; 0 for none.
    pub buffer_id: u64,
}

/// Dmabuf frames that went without app_server keeping them (replaced in
/// the queue by a newer frame, or dropped as they were): their client
/// buffers go back at the Wayland thread's next drain.
static UNSHOWN: Mutex<Vec<u64>> = Mutex::new(Vec::new());

/// The buffer ids of dmabuf frames dropped unshown since the last call.
pub fn take_unshown() -> Vec<u64> {
    std::mem::take(&mut *UNSHOWN.lock().unwrap_or_else(std::sync::PoisonError::into_inner))
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BufferReleased {
    pub buffer_id: u64,
}

impl SetBuffer {
    /// Frees what the command owns: the frame's pixels, or the dmabuf
    /// descriptor.
    ///
    /// # Safety
    /// Once per command: `data` is null or a frame from the pool, and
    /// `dmabuf_fd` is -1 or a descriptor nothing else closes.
    pub unsafe fn release(&self) {
        // SAFETY: caller's contract.
        unsafe { frame::release(self.data) };
        // Only a command without pixels carries a descriptor: a zeroed
        // payload's 0 is not one.
        if self.data.is_null() && self.dmabuf_fd >= 0 {
            // SAFETY: caller's contract.
            unsafe { libc::close(self.dmabuf_fd) };
        }
        // A receiver that keeps the buffer cleared the id (koan_queue.h).
        if self.data.is_null() && self.buffer_id != 0 {
            UNSHOWN
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .push(self.buffer_id);
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SetVisibility {
    pub window: *mut c_void,
    pub visible: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PointerMotion {
    pub toplevel: *mut c_void,
    pub time: u32,
    pub x: f64,
    pub y: f64,
    pub leave: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PointerButton {
    pub toplevel: *mut c_void,
    pub time: u32,
    pub button: u32,
    pub pressed: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PointerAxis {
    pub toplevel: *mut c_void,
    pub time: u32,
    pub horizontal: i32,
    pub steps: f64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct KeyboardKey {
    pub toplevel: *mut c_void,
    pub time: u32,
    pub key: u32,
    pub pressed: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct KeyboardModifiers {
    pub depressed: u32,
    pub latched: u32,
    pub locked: u32,
    pub group: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct KeyboardFocus {
    pub toplevel: *mut c_void,
    pub focused: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowReady {
    pub toplevel: *mut c_void,
    pub window: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ToplevelClose {
    pub toplevel: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ToplevelConfigure {
    pub toplevel: *mut c_void,
    pub width: i32,
    pub height: i32,
    pub maximized: i32,
    pub activated: i32,
    pub fullscreen: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NativeAction {
    pub window: *mut c_void,
    pub action: i32,
    pub arg: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TestPlace {
    pub toplevel: *mut c_void,
    pub x: i32,
    pub y: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TestPointer {
    pub x: f64,
    pub y: f64,
    pub button: u32,
    pub pressed: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct TestFence {
    pub serial: u32,
    pub parts: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CreatePopup {
    pub popup: *mut c_void,
    pub toplevel: *mut c_void,
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MovePopup {
    pub window: *mut c_void,
    pub x: i32,
    pub y: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PopupReady {
    pub popup: *mut c_void,
    pub window: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct OutputMode {
    pub width: i32,
    pub height: i32,
    pub refresh_mhz: i32,
    pub scale: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct KeyboardLayout {
    pub rules: *mut c_char,
    pub model: *mut c_char,
    pub layout: *mut c_char,
    pub variant: *mut c_char,
    pub options: *mut c_char,
}

/// `union koan_cmd_payload`
#[repr(C)]
#[derive(Clone, Copy)]
pub union Payload {
    pub create_window: CreateWindow,
    pub destroy_window: DestroyWindow,
    pub set_title: SetTitle,
    pub set_size: SetSize,
    pub set_buffer: SetBuffer,
    pub set_visibility: SetVisibility,
    pub pointer_motion: PointerMotion,
    pub pointer_button: PointerButton,
    pub pointer_axis: PointerAxis,
    pub keyboard_key: KeyboardKey,
    pub keyboard_modifiers: KeyboardModifiers,
    pub keyboard_focus: KeyboardFocus,
    pub window_ready: WindowReady,
    pub toplevel_close: ToplevelClose,
    pub toplevel_configure: ToplevelConfigure,
    pub native_action: NativeAction,
    pub test_place: TestPlace,
    pub test_pointer: TestPointer,
    pub test_fence: TestFence,
    pub create_popup: CreatePopup,
    pub move_popup: MovePopup,
    pub popup_ready: PopupReady,
    pub output_mode: OutputMode,
    pub keyboard_layout: KeyboardLayout,
    pub buffer_released: BufferReleased,
}

impl Payload {
    /// All zero, like C's `union koan_cmd_payload p = {0}`.
    pub fn zeroed() -> Self {
        // SAFETY: every member is plain data for which zero bytes are a
        // valid value (null pointers, zero numbers, false).
        unsafe { std::mem::zeroed() }
    }
}

/// `struct koan_list` (`koan_types.h`): the layout of libwayland's
/// `wl_list`. The queue does not link commands through it.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct KoanList {
    pub prev: *mut KoanList,
    pub next: *mut KoanList,
}

/// `struct koan_command`
#[repr(C)]
pub struct Command {
    pub type_: c_int,
    pub direction: c_int,
    pub payload: Payload,
    pub link: KoanList,
    pub completion_sem: *mut libc::sem_t,
}

/// The consumer of a command type (`koan_queue.h`).
pub fn direction_for_type(type_: c_int) -> c_int {
    match type_ {
        KOAN_CMD_POINTER_MOTION
        | KOAN_CMD_POINTER_BUTTON
        | KOAN_CMD_POINTER_AXIS
        | KOAN_CMD_KEYBOARD_KEY
        | KOAN_CMD_KEYBOARD_MODIFIERS
        | KOAN_CMD_KEYBOARD_FOCUS
        | KOAN_CMD_WINDOW_READY
        | KOAN_CMD_TOPLEVEL_CLOSE
        | KOAN_CMD_TOPLEVEL_CONFIGURE
        | KOAN_CMD_TEST_FENCE_BEGIN
        | KOAN_CMD_TEST_FENCE_PART
        | KOAN_CMD_POPUP_READY
        | KOAN_CMD_DISMISS_POPUPS
        | KOAN_CMD_OUTPUT_MODE
        | KOAN_CMD_KEYBOARD_LAYOUT
        | KOAN_CMD_BUFFER_RELEASED => KOAN_QUEUE_TO_WAYLAND,
        _ => KOAN_QUEUE_TO_APP_SERVER,
    }
}

/// A queued command. Only the queue holds it until a drain takes it.
struct Queued(Box<Command>);

// SAFETY: the raw pointers inside a command are keys or memory the queue
// owns; exactly one thread holds a command at a time.
unsafe impl Send for Queued {}

impl Drop for Queued {
    fn drop(&mut self) {
        let cmd = &mut *self.0;
        // SAFETY: the payload member matching the type is the live one,
        // and what it owns was allocated by `copy_payload` or, for frames,
        // by `frame::alloc`.
        unsafe {
            match cmd.type_ {
                KOAN_CMD_CREATE_WINDOW => {
                    libc::free(cmd.payload.create_window.title.cast());
                    libc::free(cmd.payload.create_window.app_id.cast());
                }
                KOAN_CMD_SET_TITLE => libc::free(cmd.payload.set_title.title.cast()),
                KOAN_CMD_KEYBOARD_LAYOUT => {
                    let k = cmd.payload.keyboard_layout;
                    for s in [k.rules, k.model, k.layout, k.variant, k.options] {
                        libc::free(s.cast());
                    }
                }
                KOAN_CMD_SET_BUFFER => cmd.payload.set_buffer.release(),
                _ => {}
            }
        }
    }
}

/// `strdup()`, keeping null. `Err` when out of memory.
///
/// # Safety
/// `s` is null or a NUL-terminated string.
unsafe fn c_strdup(s: *const c_char) -> Result<*mut c_char, ()> {
    if s.is_null() {
        return Ok(ptr::null_mut());
    }
    // SAFETY: caller's contract.
    let copy = unsafe { libc::strdup(s) };
    if copy.is_null() { Err(()) } else { Ok(copy) }
}

/// The queue's own copy of a payload: strings duplicated.
///
/// # Safety
/// The member of `src` matching `type_` is the live one, and its strings
/// are null or NUL-terminated.
unsafe fn copy_payload(src: &Payload, type_: c_int) -> Result<Payload, ()> {
    let mut dst = *src;
    // SAFETY: caller's contract.
    unsafe {
        match type_ {
            KOAN_CMD_CREATE_WINDOW => {
                dst.create_window.title = c_strdup(src.create_window.title)?;
                match c_strdup(src.create_window.app_id) {
                    Ok(app_id) => dst.create_window.app_id = app_id,
                    Err(()) => {
                        libc::free(dst.create_window.title.cast());
                        return Err(());
                    }
                }
            }
            KOAN_CMD_SET_TITLE => dst.set_title.title = c_strdup(src.set_title.title)?,
            KOAN_CMD_KEYBOARD_LAYOUT => {
                let k = src.keyboard_layout;
                let mut copies = [ptr::null_mut(); 5];
                for (copy, s) in copies
                    .iter_mut()
                    .zip([k.rules, k.model, k.layout, k.variant, k.options])
                {
                    match c_strdup(s) {
                        Ok(c) => *copy = c,
                        Err(()) => {
                            for c in copies {
                                libc::free(c.cast());
                            }
                            return Err(());
                        }
                    }
                }
                let [rules, model, layout, variant, options] = copies;
                dst.keyboard_layout = KeyboardLayout {
                    rules,
                    model,
                    layout,
                    variant,
                    options,
                };
            }
            _ => {}
        }
    }
    Ok(dst)
}

/// `struct koan_queue` (opaque in C).
pub struct Queue {
    pending: Mutex<VecDeque<Queued>>,
    wake_read: OwnedFd,
    wake_write: OwnedFd,
}

impl Queue {
    pub fn new() -> io::Result<Queue> {
        let mut fds = [0 as RawFd; 2];
        // Both ends non-blocking: the reader empties the pipe until it would
        // block, and writers ignore a full pipe (a wake-up is pending).
        // SAFETY: fds has room for the two descriptors.
        if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_NONBLOCK | libc::O_CLOEXEC) } != 0 {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: pipe2 just opened both; each is owned once.
        let (wake_read, wake_write) =
            unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) };
        Ok(Queue {
            pending: Mutex::new(VecDeque::new()),
            wake_read,
            wake_write,
        })
    }

    /// Readable when a command was pushed.
    pub fn wake_fd(&self) -> RawFd {
        self.wake_read.as_raw_fd()
    }

    /// A second descriptor for the read end, for an event loop to own.
    pub fn wake_fd_owned(&self) -> io::Result<OwnedFd> {
        self.wake_read.try_clone()
    }

    /// Write a wake-up byte.
    pub fn wake(&self) -> io::Result<()> {
        let byte = 0u8;
        // SAFETY: one byte from a valid buffer to our own pipe.
        let n = unsafe { libc::write(self.wake_write.as_raw_fd(), (&raw const byte).cast(), 1) };
        if n < 0 {
            let err = io::Error::last_os_error();
            if err.kind() != io::ErrorKind::WouldBlock {
                return Err(err);
            }
        }
        Ok(())
    }

    /// Empty the wake pipe.
    pub fn clear_wake(&self) {
        let mut buf = [0u8; 64];
        // SAFETY: reads into a local buffer of that size.
        while unsafe {
            libc::read(
                self.wake_read.as_raw_fd(),
                buf.as_mut_ptr().cast(),
                buf.len(),
            )
        } > 0
        {}
    }

    /// `koan_queue_push()`: copy the payload, append the command, wake the
    /// Wayland thread. A `SET_BUFFER` replaces the same window's frames
    /// still queued: only the newest is ever shown, and a client
    /// committing faster than app_server drains would otherwise queue one
    /// full-window copy per commit. Null when out of memory.
    ///
    /// # Safety
    /// The member of `payload` matching `type_` is the live one, its
    /// strings are null or NUL-terminated, and a `SET_BUFFER`'s data is
    /// null or from `frame::alloc` (the queue owns it from here on, even on
    /// failure).
    pub unsafe fn push(
        &self,
        type_: c_int,
        payload: &Payload,
        completion_sem: *mut libc::sem_t,
    ) -> *mut Command {
        // SAFETY: caller's contract.
        let Ok(payload) = (unsafe { copy_payload(payload, type_) }) else {
            if type_ == KOAN_CMD_SET_BUFFER {
                // SAFETY: caller's contract; ownership passed to us.
                unsafe { payload.set_buffer.release() };
            }
            return ptr::null_mut();
        };
        let mut queued = Queued(Box::new(Command {
            type_,
            direction: direction_for_type(type_),
            payload,
            link: KoanList {
                prev: ptr::null_mut(),
                next: ptr::null_mut(),
            },
            completion_sem,
        }));
        let cmd: *mut Command = &mut *queued.0;

        let mut superseded = Vec::new();
        {
            let mut pending = self.pending.lock().unwrap();
            if type_ == KOAN_CMD_SET_BUFFER {
                // SAFETY: SET_BUFFER's live member is set_buffer.
                let window = unsafe { payload.set_buffer.window };
                let mut kept = VecDeque::with_capacity(pending.len());
                for old in pending.drain(..) {
                    // SAFETY: as above, for the old command's type.
                    let same = old.0.type_ == KOAN_CMD_SET_BUFFER
                        && unsafe { old.0.payload.set_buffer.window } == window;
                    if same {
                        superseded.push(old);
                    } else {
                        kept.push_back(old);
                    }
                }
                *pending = kept;
            }
            pending.push_back(queued);
        }
        // Freed outside the lock.
        drop(superseded);

        if let Err(err) = self.wake() {
            log::error!("koan_queue: failed to write the wake pipe: {err}");
        }
        cmd
    }

    /// `koan_queue_drain_direction()`: process this direction's commands in
    /// the order pushed, without holding the lock; the other direction's
    /// stay queued. Returns how many were processed.
    pub fn drain(
        &self,
        direction: c_int,
        mut processor: impl FnMut(&mut Command) -> c_int,
    ) -> c_int {
        let mine: Vec<Queued> = {
            let mut pending = self.pending.lock().unwrap();
            let (mine, others): (VecDeque<Queued>, VecDeque<Queued>) =
                pending.drain(..).partition(|q| q.0.direction == direction);
            *pending = others;
            mine.into()
        };
        let mut processed = 0;
        for mut queued in mine {
            let rc = processor(&mut queued.0);
            if rc < 0 {
                log::error!("koan_queue: command processor returned {rc}");
            }
            processed += 1;
        }
        processed
    }

    /// Commands waiting, both directions.
    pub fn len(&self) -> usize {
        self.pending.lock().unwrap().len()
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }
}

/// A command for the Wayland thread, read out of its payload. Keys are
/// the handles the adapter gave app_server.
#[derive(Clone, Debug, PartialEq)]
pub enum ToWayland {
    /// app_server no longer reads the client buffer with this id.
    BufferReleased(u64),
    PointerMotion {
        toplevel: usize,
        time: u32,
        x: f64,
        y: f64,
        leave: bool,
    },
    PointerButton {
        toplevel: usize,
        time: u32,
        button: u32,
        pressed: bool,
    },
    PointerAxis {
        toplevel: usize,
        time: u32,
        horizontal: bool,
        steps: f64,
    },
    KeyboardKey {
        toplevel: usize,
        time: u32,
        key: u32,
        pressed: bool,
    },
    KeyboardModifiers,
    KeyboardFocus {
        toplevel: usize,
        focused: bool,
    },
    WindowReady {
        toplevel: usize,
        window: *mut c_void,
    },
    ToplevelClose {
        toplevel: usize,
    },
    ToplevelConfigure(ToplevelConfigure),
    PopupReady {
        popup: usize,
        window: *mut c_void,
    },
    DismissPopups,
    OutputMode(OutputMode),
    KeyboardLayout(XkbNames),
    TestFence,
}

/// xkb rules, model, layout, variant and options (`KOAN_CMD_KEYBOARD_LAYOUT`).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct XkbNames {
    pub rules: String,
    pub model: String,
    pub layout: String,
    pub variant: String,
    pub options: String,
}

/// A queue string: null is "".
///
/// # Safety
/// `s` is null or NUL-terminated.
unsafe fn text(s: *const c_char) -> String {
    if s.is_null() {
        String::new()
    } else {
        // SAFETY: caller's contract.
        unsafe { std::ffi::CStr::from_ptr(s) }
            .to_string_lossy()
            .into_owned()
    }
}

impl PartialEq for ToplevelConfigure {
    fn eq(&self, o: &Self) -> bool {
        (
            self.toplevel,
            self.width,
            self.height,
            self.maximized,
            self.activated,
            self.fullscreen,
        ) == (
            o.toplevel,
            o.width,
            o.height,
            o.maximized,
            o.activated,
            o.fullscreen,
        )
    }
}

impl std::fmt::Debug for ToplevelConfigure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "ToplevelConfigure({:p}, {}x{}, max {}, act {}, fs {})",
            self.toplevel, self.width, self.height, self.maximized, self.activated, self.fullscreen
        )
    }
}

impl PartialEq for OutputMode {
    fn eq(&self, o: &Self) -> bool {
        (self.width, self.height, self.refresh_mhz, self.scale)
            == (o.width, o.height, o.refresh_mhz, o.scale)
    }
}

impl std::fmt::Debug for OutputMode {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "OutputMode({}x{} {} mHz x{})",
            self.width, self.height, self.refresh_mhz, self.scale
        )
    }
}

impl Command {
    /// The command if it is one for the Wayland thread.
    pub fn to_wayland(&self) -> Option<ToWayland> {
        let p = &self.payload;
        // SAFETY: each arm reads the payload member of the command's type,
        // the one its producer filled.
        unsafe {
            Some(match self.type_ {
                KOAN_CMD_POINTER_MOTION => ToWayland::PointerMotion {
                    toplevel: p.pointer_motion.toplevel as usize,
                    time: p.pointer_motion.time,
                    x: p.pointer_motion.x,
                    y: p.pointer_motion.y,
                    leave: p.pointer_motion.leave != 0,
                },
                KOAN_CMD_POINTER_BUTTON => ToWayland::PointerButton {
                    toplevel: p.pointer_button.toplevel as usize,
                    time: p.pointer_button.time,
                    button: p.pointer_button.button,
                    pressed: p.pointer_button.pressed != 0,
                },
                KOAN_CMD_POINTER_AXIS => ToWayland::PointerAxis {
                    toplevel: p.pointer_axis.toplevel as usize,
                    time: p.pointer_axis.time,
                    horizontal: p.pointer_axis.horizontal != 0,
                    steps: p.pointer_axis.steps,
                },
                KOAN_CMD_KEYBOARD_KEY => ToWayland::KeyboardKey {
                    toplevel: p.keyboard_key.toplevel as usize,
                    time: p.keyboard_key.time,
                    key: p.keyboard_key.key,
                    pressed: p.keyboard_key.pressed != 0,
                },
                KOAN_CMD_KEYBOARD_MODIFIERS => ToWayland::KeyboardModifiers,
                KOAN_CMD_KEYBOARD_FOCUS => ToWayland::KeyboardFocus {
                    toplevel: p.keyboard_focus.toplevel as usize,
                    focused: p.keyboard_focus.focused != 0,
                },
                KOAN_CMD_WINDOW_READY => ToWayland::WindowReady {
                    toplevel: p.window_ready.toplevel as usize,
                    window: p.window_ready.window,
                },
                KOAN_CMD_TOPLEVEL_CLOSE => ToWayland::ToplevelClose {
                    toplevel: p.toplevel_close.toplevel as usize,
                },
                KOAN_CMD_TOPLEVEL_CONFIGURE => ToWayland::ToplevelConfigure(p.toplevel_configure),
                KOAN_CMD_POPUP_READY => ToWayland::PopupReady {
                    popup: p.popup_ready.popup as usize,
                    window: p.popup_ready.window,
                },
                KOAN_CMD_DISMISS_POPUPS => ToWayland::DismissPopups,
                KOAN_CMD_OUTPUT_MODE => ToWayland::OutputMode(p.output_mode),
                KOAN_CMD_KEYBOARD_LAYOUT => {
                    let k = p.keyboard_layout;
                    ToWayland::KeyboardLayout(XkbNames {
                        rules: text(k.rules),
                        model: text(k.model),
                        layout: text(k.layout),
                        variant: text(k.variant),
                        options: text(k.options),
                    })
                }
                KOAN_CMD_TEST_FENCE_BEGIN | KOAN_CMD_TEST_FENCE_PART => ToWayland::TestFence,
                KOAN_CMD_BUFFER_RELEASED => {
                    ToWayland::BufferReleased(p.buffer_released.buffer_id)
                }
                _ => return None,
            })
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CStr;

    fn set_buffer(window: usize, size: usize) -> Payload {
        let mut p = Payload::zeroed();
        p.set_buffer = SetBuffer {
            window: window as *mut c_void,
            data: frame::alloc(size),
            width: 1,
            height: 1,
            stride: 4,
            format: 0,
            scale: 1.0,
            acked_width: 0,
            acked_height: 0,
            dmabuf_fd: -1,
            dmabuf_offset: 0,
            buffer_id: 0,
        };
        p
    }

    #[test]
    fn drain_takes_only_its_direction_in_order() {
        let q = Queue::new().unwrap();
        let mut p = Payload::zeroed();
        for (i, type_) in [
            KOAN_CMD_SET_SIZE,
            KOAN_CMD_WINDOW_READY,
            KOAN_CMD_SET_VISIBILITY,
            KOAN_CMD_POINTER_MOTION,
        ]
        .into_iter()
        .enumerate()
        {
            p.set_size.width = i as i32;
            assert!(!unsafe { q.push(type_, &p, ptr::null_mut()) }.is_null());
        }
        let mut seen = Vec::new();
        let n = q.drain(KOAN_QUEUE_TO_APP_SERVER, |cmd| {
            seen.push((cmd.type_, unsafe { cmd.payload.set_size.width }));
            0
        });
        assert_eq!(n, 2);
        assert_eq!(seen, [(KOAN_CMD_SET_SIZE, 0), (KOAN_CMD_SET_VISIBILITY, 2)]);
        assert_eq!(q.len(), 2);
        let n = q.drain(KOAN_QUEUE_TO_WAYLAND, |cmd| {
            assert_eq!(cmd.direction, KOAN_QUEUE_TO_WAYLAND);
            0
        });
        assert_eq!(n, 2);
        assert!(q.is_empty());
    }

    #[test]
    fn strings_are_copied() {
        let q = Queue::new().unwrap();
        let title = c"Title".to_owned();
        let mut p = Payload::zeroed();
        p.create_window.title = title.as_ptr().cast_mut();
        unsafe { q.push(KOAN_CMD_CREATE_WINDOW, &p, ptr::null_mut()) };
        drop(title);
        q.drain(KOAN_QUEUE_TO_APP_SERVER, |cmd| {
            let cw = unsafe { cmd.payload.create_window };
            assert_eq!(unsafe { CStr::from_ptr(cw.title) }, c"Title");
            assert!(cw.app_id.is_null());
            0
        });
    }

    #[test]
    fn newer_frame_replaces_queued_one_of_same_window() {
        let q = Queue::new().unwrap();
        unsafe {
            q.push(KOAN_CMD_SET_BUFFER, &set_buffer(1, 64), ptr::null_mut());
            q.push(KOAN_CMD_SET_BUFFER, &set_buffer(2, 64), ptr::null_mut());
            q.push(KOAN_CMD_DESTROY_WINDOW, &Payload::zeroed(), ptr::null_mut());
            q.push(KOAN_CMD_SET_BUFFER, &set_buffer(1, 128), ptr::null_mut());
        }
        let mut seen = Vec::new();
        q.drain(KOAN_QUEUE_TO_APP_SERVER, |cmd| {
            if cmd.type_ == KOAN_CMD_SET_BUFFER {
                seen.push(unsafe { cmd.payload.set_buffer.window } as usize);
            } else {
                seen.push(0);
            }
            0
        });
        assert_eq!(seen, [2, 0, 1]);
    }

    fn dmabuf_frame(window: usize, buffer_id: u64) -> Payload {
        let mut p = Payload::zeroed();
        p.set_buffer = SetBuffer {
            window: window as *mut c_void,
            data: ptr::null_mut(),
            width: 1,
            height: 1,
            stride: 4,
            format: 0,
            scale: 1.0,
            acked_width: 0,
            acked_height: 0,
            dmabuf_fd: -1,
            dmabuf_offset: 0,
            buffer_id,
        };
        p
    }

    #[test]
    fn dmabuf_frames_not_kept_go_back_to_the_client() {
        let q = Queue::new().unwrap();
        let _ = take_unshown();
        unsafe {
            q.push(KOAN_CMD_SET_BUFFER, &dmabuf_frame(7, 101), ptr::null_mut());
            // replaces 101 before app_server saw it
            q.push(KOAN_CMD_SET_BUFFER, &dmabuf_frame(7, 102), ptr::null_mut());
            q.push(KOAN_CMD_SET_BUFFER, &dmabuf_frame(8, 201), ptr::null_mut());
        }
        assert_eq!(take_unshown(), [101]);
        q.drain(KOAN_QUEUE_TO_APP_SERVER, |cmd| {
            // app_server keeps 102 (an overlay) and lets 201 go (a copy)
            if unsafe { cmd.payload.set_buffer.buffer_id } == 102 {
                cmd.payload.set_buffer.buffer_id = 0;
            }
            0
        });
        assert_eq!(take_unshown(), [201]);
    }

    #[test]
    fn push_wakes_the_wayland_thread() {
        let q = Queue::new().unwrap();
        let readable = |q: &Queue| {
            let mut pfd = libc::pollfd {
                fd: q.wake_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            unsafe { libc::poll(&mut pfd, 1, 0) == 1 }
        };
        assert!(!readable(&q));
        unsafe { q.push(KOAN_CMD_OUTPUT_MODE, &Payload::zeroed(), ptr::null_mut()) };
        assert!(readable(&q));
        q.clear_wake();
        assert!(!readable(&q));
    }
}
