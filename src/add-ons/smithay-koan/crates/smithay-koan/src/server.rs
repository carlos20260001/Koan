//! The Wayland server: socket, event loop, Smithay's protocol state and
//! handlers, input from app_server (`include/koan_server.h`).
//!
//! `create` and `add_socket` run on app_server's thread and build only
//! what may cross threads (the queue, the bound socket). Smithay's state is
//! made on the thread that first runs the loop ([`run`] or [`dispatch`])
//! and lives in its thread-local [`Runtime`]; nothing else touches it.

use std::{
    cell::RefCell,
    collections::HashMap,
    ffi::{CString, c_char, c_int},
    os::{
        fd::{AsFd, AsRawFd, RawFd},
        unix::ffi::OsStrExt,
    },
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, AtomicUsize, Ordering},
    },
    time::{Duration, Instant},
};

use smithay::{
    backend::{
        allocator::{Format, Fourcc, Modifier, dmabuf::Dmabuf},
        input::{Axis, AxisSource, ButtonState, InputTime, KeyState},
        renderer::{
            ImportDma,
            pixman::PixmanRenderer,
            utils::{Buffer, on_commit_buffer_handler, with_renderer_surface_state},
        },
    },
    delegate_dispatch2,
    desktop::{PopupKind, PopupManager, WindowSurfaceType, utils::send_frames_surface_tree},
    input::{
        Seat, SeatHandler, SeatState,
        dnd::{DndGrabHandler, GrabType, Source},
        keyboard::{FilterResult, Keycode, XkbConfig},
        pointer::{AxisFrame, ButtonEvent, CursorImageStatus, MotionEvent},
    },
    output::Output,
    reexports::{
        calloop::{
            EventLoop, Interest, LoopHandle, LoopSignal, Mode as CalloopMode, PostAction,
            generic::Generic,
            timer::{TimeoutAction, Timer},
        },
        wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode as DecorationMode,
        wayland_server::{
            Client, Display, DisplayHandle, ListeningSocket, Resource,
            backend::{ClientData, ClientId, DisconnectReason},
            protocol::{
                wl_buffer::WlBuffer, wl_output::WlOutput, wl_seat::WlSeat, wl_surface::WlSurface,
            },
        },
    },
    utils::{Point, SERIAL_COUNTER, Serial, Transform},
    wayland::{
        buffer::BufferHandler,
        compositor::{
            CompositorClientState, CompositorHandler, CompositorState, TraversalAction, get_parent,
            is_sync_subsurface, send_surface_state, with_states, with_surface_tree_downward,
        },
        fractional_scale::{
            FractionalScaleHandler, FractionalScaleManagerState, with_fractional_scale,
        },
        output::{OutputHandler, OutputManagerState},
        pointer_constraints::PointerConstraintsHandler,
        selection::{
            SelectionHandler,
            data_device::{
                DataDeviceHandler, DataDeviceState, WaylandDndGrabHandler, set_data_device_focus,
            },
        },
        shell::{
            kde::decoration::{KdeDecorationHandler, KdeDecorationState},
            xdg::{
                PopupSurface, PositionerState, ToplevelSurface, XdgShellHandler, XdgShellState,
                XdgToplevelSurfaceData,
                decoration::{XdgDecorationHandler, XdgDecorationState},
            },
        },
        dmabuf::{DmabufFeedbackBuilder, DmabufGlobal, DmabufHandler, DmabufState, ImportNotifier},
        shm::{ShmHandler, ShmState},
        viewporter::ViewporterState,
    },
};

use crate::{
    adapter::{Adapter, Key, set_info},
    backend::{self, OutputMode},
    compose,
    ffi::NativeWindow,
    queue::{KOAN_QUEUE_TO_WAYLAND, KOAN_STATE_ENTER, KOAN_STATE_KEEP, Queue, ToWayland},
};

// ---------------------------------------------------------------------------
// Process-wide part (any thread)
// ---------------------------------------------------------------------------

struct Shared {
    handle: usize,
    queue: Arc<Queue>,
    socket: Option<ListeningSocket>,
    socket_name: Option<CString>,
    signal: Option<LoopSignal>,
    event_fd: RawFd,
}

static SHARED: Mutex<Option<Shared>> = Mutex::new(None);
static TERMINATE: AtomicBool = AtomicBool::new(false);
static NEXT_HANDLE: AtomicUsize = AtomicUsize::new(0);

pub fn exists() -> bool {
    SHARED.lock().unwrap().is_some()
}

fn is_handle(handle: usize) -> bool {
    SHARED
        .lock()
        .unwrap()
        .as_ref()
        .is_some_and(|s| s.handle == handle)
}

pub fn queue() -> Option<Arc<Queue>> {
    SHARED.lock().unwrap().as_ref().map(|s| s.queue.clone())
}

/// The queue as C sees it (`koan_adapter_queue()`), null without a server.
pub fn queue_ptr() -> *mut Queue {
    SHARED
        .lock()
        .unwrap()
        .as_ref()
        .map_or(std::ptr::null_mut(), |s| Arc::as_ptr(&s.queue).cast_mut())
}

/// A new server and its queue; None if one exists.
pub fn create() -> Option<usize> {
    let mut shared = SHARED.lock().unwrap();
    if shared.is_some() {
        log::error!("koan: a Wayland server exists already");
        return None;
    }
    let queue = match Queue::new() {
        Ok(q) => Arc::new(q),
        Err(err) => {
            log::error!("koan: cannot create the command queue: {err}");
            return None;
        }
    };
    let handle = 0x4b00 + 16 * NEXT_HANDLE.fetch_add(1, Ordering::Relaxed);
    TERMINATE.store(false, Ordering::SeqCst);
    *shared = Some(Shared {
        handle,
        queue,
        socket: None,
        socket_name: None,
        signal: None,
        event_fd: -1,
    });
    Some(handle)
}

/// Bind wayland-N in XDG_RUNTIME_DIR; its name for WAYLAND_DISPLAY.
pub fn add_socket(handle: usize) -> Option<*const c_char> {
    let mut guard = SHARED.lock().unwrap();
    let shared = guard.as_mut().filter(|s| s.handle == handle)?;
    if let Some(name) = &shared.socket_name {
        return Some(name.as_ptr());
    }
    let socket = match ListeningSocket::bind_auto("wayland", 0..33) {
        Ok(s) => s,
        Err(err) => {
            log::error!("koan: cannot bind a Wayland socket: {err}");
            return None;
        }
    };
    let name = CString::new(socket.socket_name()?.as_bytes()).ok()?;
    log::info!("koan: listening on {}", name.to_string_lossy());
    shared.socket = Some(socket);
    let ptr = name.as_ptr();
    shared.socket_name = Some(name);
    Some(ptr)
}

pub fn event_fd(handle: usize) -> c_int {
    SHARED
        .lock()
        .unwrap()
        .as_ref()
        .filter(|s| s.handle == handle)
        .map_or(-1, |s| s.event_fd)
}

pub fn terminate(handle: usize) {
    if !is_handle(handle) {
        return;
    }
    TERMINATE.store(true, Ordering::SeqCst);
    if let Some(signal) = SHARED
        .lock()
        .unwrap()
        .as_ref()
        .and_then(|s| s.signal.clone())
    {
        signal.wakeup();
    }
}

pub fn set_output_mode(mode: OutputMode) -> bool {
    if !backend::set_mode(mode) {
        return false;
    }
    RUNTIME.with(|rt| {
        if let Ok(mut rt) = rt.try_borrow_mut()
            && let Some(rt) = rt.as_mut()
        {
            rt.state.output_changed();
        }
    });
    true
}

/// Run until [`terminate`]; the Smithay state is dropped before returning.
pub fn run(handle: usize) {
    if !ensure_runtime(handle) {
        return;
    }
    while !TERMINATE.load(Ordering::SeqCst) {
        if !iterate(None) {
            break;
        }
    }
    RUNTIME.with_borrow_mut(|rt| rt.take());
    log::info!("koan: event loop ended");
}

pub fn dispatch(handle: usize, timeout_ms: c_int) -> bool {
    if !ensure_runtime(handle) {
        return false;
    }
    let timeout = u64::try_from(timeout_ms).ok().map(Duration::from_millis);
    iterate(timeout)
}

/// app_server -> Wayland commands, outside the event loop's own wake-up.
pub fn drain_commands() -> c_int {
    RUNTIME.with(|rt| match rt.try_borrow_mut() {
        Ok(mut rt) => rt.as_mut().map_or(-1, |rt| rt.state.drain()),
        Err(_) => -1,
    })
}

pub fn destroy(handle: usize) {
    if !is_handle(handle) {
        return;
    }
    RUNTIME.with_borrow_mut(|rt| rt.take());
    *SHARED.lock().unwrap() = None;
    crate::frame::trim();
}

// ---------------------------------------------------------------------------
// Wayland thread
// ---------------------------------------------------------------------------

struct Runtime {
    event_loop: EventLoop<'static, KoanState>,
    display: Display<KoanState>,
    state: KoanState,
}

thread_local! {
    static RUNTIME: RefCell<Option<Runtime>> = const { RefCell::new(None) };
}

fn ensure_runtime(handle: usize) -> bool {
    if !is_handle(handle) {
        return false;
    }
    RUNTIME.with_borrow_mut(|rt| {
        if rt.is_none() {
            match Runtime::new() {
                Ok(new) => *rt = Some(new),
                Err(err) => log::error!("koan: cannot start the event loop: {err}"),
            }
        }
        rt.is_some()
    })
}

/// One event loop round: wait, read client requests, flush the answers.
fn iterate(timeout: Option<Duration>) -> bool {
    RUNTIME.with_borrow_mut(|rt| {
        let Some(rt) = rt.as_mut() else { return false };
        if let Err(err) = rt.event_loop.dispatch(timeout, &mut rt.state) {
            log::error!("koan: event loop: {err}");
            return false;
        }
        if let Err(err) = rt.display.dispatch_clients(&mut rt.state) {
            log::error!("koan: dispatching clients: {err}");
            return false;
        }
        rt.state.popups.cleanup();
        let _ = rt.display.flush_clients();
        true
    })
}

impl Runtime {
    fn new() -> Result<Runtime, Box<dyn std::error::Error>> {
        let event_loop: EventLoop<'static, KoanState> = EventLoop::try_new()?;
        let mut display: Display<KoanState> = Display::new()?;
        let dh = display.handle();
        let handle = event_loop.handle();

        let (queue, socket) = {
            let mut guard = SHARED.lock().unwrap();
            let shared = guard.as_mut().ok_or("no server")?;
            shared.signal = Some(event_loop.get_signal());
            shared.event_fd = event_loop.as_fd().as_raw_fd();
            (shared.queue.clone(), shared.socket.take())
        };

        // Client requests: the loop only wakes; `iterate` dispatches them.
        let poll_fd = display.backend().poll_fd().try_clone_to_owned()?;
        handle.insert_source(
            Generic::new(poll_fd, Interest::READ, CalloopMode::Level),
            |_, _, _| Ok(PostAction::Continue),
        )?;

        if let Some(socket) = socket {
            handle.insert_source(
                Generic::new(socket, Interest::READ, CalloopMode::Level),
                |_, socket, state: &mut KoanState| {
                    while let Some(stream) = socket.accept()? {
                        if let Err(err) = state
                            .dh
                            .insert_client(stream, Arc::new(ClientState::default()))
                        {
                            log::error!("koan: cannot add a client: {err}");
                        }
                    }
                    Ok(PostAction::Continue)
                },
            )?;
        }

        handle.insert_source(
            Generic::new(queue.wake_fd_owned()?, Interest::READ, CalloopMode::Level),
            |_, _, state: &mut KoanState| {
                state.queue.clear_wake();
                state.drain();
                Ok(PostAction::Continue)
            },
        )?;

        let state = KoanState::new(&dh, handle, queue)?;
        Ok(Runtime {
            event_loop,
            display,
            state,
        })
    }
}

#[derive(Default)]
pub struct ClientState {
    compositor_state: CompositorClientState,
}

impl ClientData for ClientState {
    fn initialized(&self, _client_id: ClientId) {}
    fn disconnected(&self, _client_id: ClientId, _reason: DisconnectReason) {}
}

pub struct KoanState {
    pub dh: DisplayHandle,
    loop_handle: LoopHandle<'static, KoanState>,
    queue: Arc<Queue>,
    compositor_state: CompositorState,
    xdg_shell_state: XdgShellState,
    shm_state: ShmState,
    dmabuf_state: DmabufState,
    _dmabuf_global: Option<DmabufGlobal>,
    _output_manager_state: OutputManagerState,
    seat_state: SeatState<KoanState>,
    data_device_state: DataDeviceState,
    _viewporter_state: ViewporterState,
    _fractional_scale_state: FractionalScaleManagerState,
    _xdg_decoration_state: XdgDecorationState,
    kde_decoration_state: KdeDecorationState,
    seat: Seat<KoanState>,
    output: Output,
    pub popups: PopupManager,
    renderer: PixmanRenderer,
    pub adapter: Adapter,
    frame_pending: Vec<WlSurface>,
    frame_timer_armed: bool,
    /// Client buffers app_server shows as they are (zero copy), by id:
    /// holding one keeps Smithay from sending wl_buffer.release until
    /// app_server says it no longer reads it (KOAN_CMD_BUFFER_RELEASED).
    held: HashMap<u64, Buffer>,
    next_buffer_id: u64,
    start: Instant,
}

fn has_buffer(surface: &WlSurface) -> bool {
    with_renderer_surface_state(surface, |s| s.buffer().is_some()).unwrap_or(false)
}

fn root_of(surface: &WlSurface) -> WlSurface {
    let mut root = surface.clone();
    while let Some(parent) = get_parent(&root) {
        root = parent;
    }
    root
}

impl KoanState {
    fn new(
        dh: &DisplayHandle,
        loop_handle: LoopHandle<'static, KoanState>,
        queue: Arc<Queue>,
    ) -> Result<KoanState, Box<dyn std::error::Error>> {
        let mut seat_state = SeatState::new();
        let mut seat = seat_state.new_wl_seat(dh, "seat0");
        // Clients repeat keys themselves from this; app_server's repeats
        // are dropped by its bridge.
        seat.add_keyboard(XkbConfig::default(), 600, 25)?;
        seat.add_pointer();
        // GPU clients share their buffers as dmabufs; the feedback names the
        // render node, which is how Mesa picks the hardware driver (with
        // wl_shm alone EGL falls back to llvmpipe, and a hardware Vulkan
        // swapchain cannot be made). Linear only: the pixman renderer maps
        // the buffers to compose them.
        let mut dmabuf_state = DmabufState::new();
        let dmabuf_global = backend::render_node().and_then(|device| {
            let formats = [Fourcc::Argb8888, Fourcc::Xrgb8888, Fourcc::Abgr8888, Fourcc::Xbgr8888]
                .map(|code| Format { code, modifier: Modifier::Linear });
            match DmabufFeedbackBuilder::new(device, formats).build() {
                Ok(feedback) => Some(
                    dmabuf_state.create_global_with_default_feedback::<Self>(dh, &feedback),
                ),
                Err(err) => {
                    log::warn!("koan: no dmabuf feedback: {err}");
                    None
                }
            }
        });
        Ok(KoanState {
            dh: dh.clone(),
            loop_handle,
            queue,
            compositor_state: CompositorState::new_v6::<Self>(dh),
            xdg_shell_state: XdgShellState::new::<Self>(dh),
            shm_state: ShmState::new::<Self>(dh, vec![]),
            dmabuf_state,
            _dmabuf_global: dmabuf_global,
            _output_manager_state: OutputManagerState::new_with_xdg_output::<Self>(dh),
            seat_state,
            data_device_state: DataDeviceState::new::<Self>(dh),
            _viewporter_state: ViewporterState::new::<Self>(dh),
            _fractional_scale_state: FractionalScaleManagerState::new::<Self>(dh),
            _xdg_decoration_state: XdgDecorationState::new::<Self>(dh),
            kde_decoration_state: KdeDecorationState::new::<Self>(
                dh,
                smithay::reexports::wayland_protocols_misc::server_decoration::server::org_kde_kwin_server_decoration_manager::Mode::Server,
            ),
            seat,
            output: backend::create_output(dh),
            popups: PopupManager::default(),
            renderer: PixmanRenderer::new()?,
            adapter: Adapter::default(),
            frame_pending: Vec::new(),
            frame_timer_armed: false,
            held: HashMap::new(),
            next_buffer_id: 1,
            start: Instant::now(),
        })
    }

    // ---- commands from app_server ------------------------------------------

    pub fn drain(&mut self) -> c_int {
        let queue = self.queue.clone();
        let processed = queue.drain(KOAN_QUEUE_TO_WAYLAND, |cmd| {
            if let Some(cmd) = cmd.to_wayland() {
                self.process_command(cmd);
            }
            0
        });
        self.release_unshown();
        processed
    }

    /// Give back the buffers of dmabuf frames app_server never kept.
    fn release_unshown(&mut self) {
        for id in crate::queue::take_unshown() {
            self.held.remove(&id);
        }
    }

    pub fn process_command(&mut self, cmd: ToWayland) {
        match cmd {
            ToWayland::BufferReleased(id) => {
                self.held.remove(&id);
            }
            ToWayland::WindowReady { toplevel, window } => self
                .adapter
                .window_ready(toplevel, NativeWindow::new(window)),
            ToWayland::PopupReady { popup, window } => {
                self.adapter.popup_ready(popup, NativeWindow::new(window))
            }
            ToWayland::DismissPopups => self.dismiss_popups(None),
            ToWayland::PointerMotion {
                toplevel,
                time,
                x,
                y,
                leave,
            } => {
                if leave {
                    self.pointer_leave(toplevel);
                } else {
                    self.pointer_motion(toplevel, time, x, y);
                }
            }
            ToWayland::PointerButton {
                toplevel,
                time,
                button,
                pressed,
            } => self.pointer_button(toplevel, time, button, pressed),
            ToWayland::PointerAxis {
                toplevel,
                time,
                horizontal,
                steps,
            } => self.pointer_axis(toplevel, time, horizontal, steps),
            ToWayland::KeyboardKey {
                toplevel,
                time,
                key,
                pressed,
            } => self.keyboard_key(toplevel, time, key, pressed),
            ToWayland::KeyboardFocus { toplevel, focused } => {
                self.keyboard_focus(toplevel, focused)
            }
            ToWayland::ToplevelClose { toplevel } => {
                if let Some(t) = self.adapter.toplevel(toplevel) {
                    t.surface.send_close();
                }
            }
            ToWayland::ToplevelConfigure(c) => self.configure(c),
            ToWayland::OutputMode(m) => {
                if backend::set_mode(OutputMode {
                    width: m.width,
                    height: m.height,
                    refresh_mhz: m.refresh_mhz,
                    scale: m.scale,
                }) {
                    self.output_changed();
                }
            }
            ToWayland::KeyboardLayout(names) => self.set_keyboard_layout(&names),
            // Modifiers follow from the keys; the test fence is not ported.
            ToWayland::KeyboardModifiers | ToWayland::TestFence => {}
        }
    }

    /// `KOAN_CMD_TOPLEVEL_CONFIGURE`: app_server's size and state.
    fn configure(&mut self, c: crate::queue::ToplevelConfigure) {
        use smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel::State;
        let key = c.toplevel as Key;
        let Some(t) = self.adapter.toplevel(key) else {
            return;
        };
        let surface = t.surface.clone();
        surface.with_pending_state(|s| {
            if c.width > 0 && c.height > 0 {
                s.size = Some((c.width, c.height).into());
            }
            let mut set = |state: State, on: bool| {
                if on {
                    s.states.set(state);
                } else {
                    s.states.unset(state);
                }
            };
            if c.maximized >= 0 {
                set(State::Maximized, c.maximized != 0);
            }
            if c.fullscreen != KOAN_STATE_KEEP {
                set(State::Fullscreen, c.fullscreen == KOAN_STATE_ENTER);
            }
            if c.activated >= 0 {
                set(State::Activated, c.activated != 0);
            }
        });
        if surface.is_initial_configure_sent() {
            // An answer to a state request needs a configure even when the
            // state was kept.
            if c.maximized >= 0 || c.fullscreen != KOAN_STATE_KEEP {
                surface.send_configure();
            } else {
                surface.send_pending_configure();
            }
        }
        if c.activated == 0 {
            self.dismiss_popups(Some(key));
        }
    }

    /// The native keymap changed (or the server started): every client
    /// gets the new keymap through wl_keyboard.keymap.
    fn set_keyboard_layout(&mut self, names: &crate::queue::XkbNames) {
        fn or<'a>(s: &'a str, default: &'a str) -> &'a str {
            if s.is_empty() { default } else { s }
        }
        let config = XkbConfig {
            rules: or(&names.rules, "evdev"),
            model: or(&names.model, "pc105"),
            layout: or(&names.layout, "us"),
            variant: &names.variant,
            options: (!names.options.is_empty()).then(|| names.options.clone()),
        };
        let keyboard = self.seat.get_keyboard().unwrap();
        match keyboard.set_xkb_config(self, config) {
            Ok(()) => log::info!("koan: keyboard layout {} {}", names.layout, names.variant),
            Err(err) => log::error!(
                "koan: keyboard layout {} {}: {err:?}",
                names.layout,
                names.variant
            ),
        }
    }

    fn dismiss_popups(&mut self, toplevel: Option<Key>) {
        for popup in self.adapter.grabbing_popups(toplevel) {
            popup.send_popup_done();
        }
    }

    // ---- surfaces ------------------------------------------------------------

    fn toplevel_commit(&mut self, key: Key) {
        let Some(t) = self.adapter.toplevel(key) else {
            return;
        };
        t.window.on_commit();
        let surface = t.surface.clone();
        let mapped = t.mapped;
        let root = surface.wl_surface().clone();
        // An unmap (null buffer) also resets the xdg surface, so it is
        // handled before the configure it then needs.
        if !has_buffer(&root) && mapped {
            self.adapter.unmap(key);
        }
        if !surface.is_initial_configure_sent() {
            // 0x0: the client picks its size.
            surface.send_configure();
            return;
        }
        if !has_buffer(&root) {
            return;
        }
        if !mapped {
            self.adapter.map(key);
        }
        self.compose_toplevel(key);
        self.presented(&root);
    }

    /// Compose and deliver if anything visible changed.
    fn compose_toplevel(&mut self, key: Key) {
        let Some(t) = self.adapter.toplevel(key) else {
            return;
        };
        let root = t.surface.wl_surface().clone();
        let content = Adapter::window_box(t);
        let scale = backend::mode().exact_scale();
        let signature = compose::signature(&root, content, scale);
        if t.composed == Some(signature) {
            return;
        }
        let acked = t.surface.with_committed_state(|s| {
            s.and_then(|s| s.size)
                .map_or((0, 0), |size| (size.w, size.h))
        });
        if let Some(t) = self.adapter.toplevel_mut(key) {
            t.composed = Some(signature);
        }
        // A window that is one GPU buffer goes to app_server as that buffer,
        // which is held until app_server is done with it.
        if let Some(mut direct) = compose::direct_dmabuf(&root, content, scale)
            && let Some(buffer) = with_renderer_surface_state(&root, |s| s.buffer().cloned()).flatten()
        {
            let id = self.next_buffer_id;
            self.next_buffer_id += 1;
            direct.id = id;
            self.held.insert(id, buffer);
            if self.adapter.deliver_dmabuf(key, direct, acked).is_ok() {
                // a frame it replaced in the queue was never shown
                self.release_unshown();
                return;
            }
            self.held.remove(&id);
        }
        if let Some(frame) = compose::compose(&mut self.renderer, &root, content, scale) {
            self.adapter.deliver(key, frame, acked);
        }
    }

    fn popup_commit(&mut self, key: Key) {
        let Some(p) = self.adapter.popup_mut(key) else {
            return;
        };
        let surface = p.surface.clone();
        let (shown, grabbing) = (p.shown, p.grabbing);
        let root = surface.wl_surface().clone();
        if !has_buffer(&root) && shown {
            self.popup_hidden(&surface);
            self.adapter.popup_hide(key);
        }
        if !surface.is_initial_configure_sent() {
            let _ = surface.send_configure();
            return;
        }
        if !has_buffer(&root) {
            return;
        }
        let geometry = compose::content_box(&root);
        let Some((toplevel, position)) = self.adapter.popup_place(&surface) else {
            return;
        };
        self.adapter
            .popup_show(key, toplevel, position, (geometry.size.w, geometry.size.h));
        if !shown && grabbing {
            self.popup_keyboard(&surface, toplevel);
        }
        let scale = backend::mode().exact_scale();
        let signature = compose::signature(&root, geometry, scale);
        let Some(p) = self.adapter.popup_mut(key) else {
            return;
        };
        if p.composed != Some(signature) {
            p.composed = Some(signature);
            if let Some(frame) = compose::compose(&mut self.renderer, &root, geometry, scale) {
                self.adapter.popup_deliver(key, frame);
            }
        }
        self.presented(&root);
    }

    /// Tell the tree which output it is on and at what scale, and answer
    /// its frame callbacks at the next tick, never inside the commit: a
    /// client asking for a frame from every callback would spin.
    fn presented(&mut self, root: &WlSurface) {
        let mode = backend::mode();
        let (integer, exact) = (mode.integer_scale(), mode.exact_scale());
        let output = &self.output;
        with_surface_tree_downward(
            root,
            (),
            |_, _, _| TraversalAction::DoChildren(()),
            |surface, states, _| {
                output.enter(surface);
                send_surface_state(surface, states, integer, Transform::Normal);
                with_fractional_scale(states, |fs| fs.set_preferred_scale(exact));
            },
            |_, _, _| true,
        );
        if !self.frame_pending.contains(root) {
            self.frame_pending.push(root.clone());
        }
        if !self.frame_timer_armed {
            self.frame_timer_armed = true;
            let timer = Timer::from_duration(Duration::from_millis(mode.frame_interval_ms()));
            if let Err(err) = self.loop_handle.insert_source(timer, |_, _, state| {
                state.frame_timer_armed = false;
                state.send_frames();
                TimeoutAction::Drop
            }) {
                log::error!("koan: frame timer: {err}");
                self.frame_timer_armed = false;
            }
        }
    }

    fn send_frames(&mut self) {
        let now = self.start.elapsed();
        let output = self.output.clone();
        for root in std::mem::take(&mut self.frame_pending) {
            if root.is_alive() {
                send_frames_surface_tree(&root, &output, now, Some(Duration::ZERO), |_, _| {
                    Some(output.clone())
                });
            }
        }
    }

    /// The screen changed: new mode and scale for clients, every window
    /// composed again.
    pub fn output_changed(&mut self) {
        backend::apply_mode(&self.output, backend::mode());
        let keys: Vec<(Key, WlSurface)> = self
            .adapter
            .toplevels
            .iter()
            .filter(|t| t.mapped)
            .map(|t| (t.key, t.surface.wl_surface().clone()))
            .collect();
        for (key, root) in keys {
            self.compose_toplevel(key);
            self.presented(&root);
        }
    }

    fn update_info(&mut self, surface: &ToplevelSurface) {
        let Some(key) = self
            .adapter
            .toplevel_by_surface(surface.wl_surface())
            .map(|t| t.key)
        else {
            return;
        };
        let (title, app_id) = with_states(surface.wl_surface(), |states| {
            states
                .data_map
                .get::<XdgToplevelSurfaceData>()
                .map(|d| {
                    let d = d.lock().unwrap();
                    (d.title.clone(), d.app_id.clone())
                })
                .unwrap_or_default()
        });
        let pid = self.client_pid(surface.wl_surface());
        set_info(key, title.clone(), app_id, pid);
        self.adapter.title_changed(key, title);
    }

    fn client_pid(&self, surface: &WlSurface) -> i32 {
        surface
            .client()
            .and_then(|c: Client| c.get_credentials(&self.dh).ok())
            .map_or(0, |c| c.pid)
    }

    // ---- input from app_server ----------------------------------------------

    /// The toplevel a surface belongs to: its own tree, or one of its
    /// popups' trees (menus).
    fn toplevel_of(&self, surface: &WlSurface) -> Option<Key> {
        let root = root_of(surface);
        if let Some(t) = self
            .adapter
            .toplevels
            .iter()
            .find(|t| t.surface.wl_surface() == &root)
        {
            return Some(t.key);
        }
        let popup = self
            .adapter
            .popups
            .iter()
            .find(|p| p.surface.wl_surface() == &root)?;
        self.adapter.popup_place(&popup.surface).map(|(k, _)| k)
    }

    fn pointer_focus_in(&self, key: Key) -> bool {
        let pointer = self.seat.get_pointer().unwrap();
        pointer
            .current_focus()
            .is_some_and(|s| self.toplevel_of(&s) == Some(key))
    }

    /// (x, y): window-content coordinates, as the window box.
    pub fn pointer_motion(&mut self, key: Key, time: u32, x: f64, y: f64) {
        let Some(t) = self.adapter.toplevel(key) else {
            return;
        };
        if !t.mapped {
            return;
        }
        let content = Adapter::window_box(t);
        let location: Point<f64, _> =
            (x + f64::from(content.loc.x), y + f64::from(content.loc.y)).into();
        let under = t
            .window
            .surface_under(location, WindowSurfaceType::ALL)
            .map(|(surface, origin)| (surface, origin.to_f64()));
        if under.is_none() && !self.pointer_focus_in(key) {
            return;
        }
        let pointer = self.seat.get_pointer().unwrap();
        pointer.motion(
            self,
            under,
            &MotionEvent {
                location,
                serial: SERIAL_COUNTER.next_serial(),
                time: InputTime::from_millis(time),
            },
        );
        pointer.frame(self);
    }

    pub fn pointer_leave(&mut self, key: Key) {
        let pointer = self.seat.get_pointer().unwrap();
        if pointer.is_grabbed() || !self.pointer_focus_in(key) {
            return;
        }
        let location = pointer.current_location();
        pointer.motion(
            self,
            None,
            &MotionEvent {
                location,
                serial: SERIAL_COUNTER.next_serial(),
                time: InputTime::now(),
            },
        );
        pointer.frame(self);
    }

    pub fn pointer_button(&mut self, key: Key, time: u32, button: u32, pressed: bool) {
        if !self.pointer_focus_in(key) {
            return;
        }
        let pointer = self.seat.get_pointer().unwrap();
        pointer.button(
            self,
            &ButtonEvent {
                serial: SERIAL_COUNTER.next_serial(),
                time: InputTime::from_millis(time),
                button,
                state: if pressed {
                    ButtonState::Pressed
                } else {
                    ButtonState::Released
                },
            },
        );
        pointer.frame(self);
    }

    pub fn pointer_axis(&mut self, key: Key, time: u32, horizontal: bool, steps: f64) {
        if !self.pointer_focus_in(key) {
            return;
        }
        let axis = if horizontal {
            Axis::Horizontal
        } else {
            Axis::Vertical
        };
        // One wheel click: 15 units (libinput's default), 120 in v120.
        let frame = AxisFrame::new(InputTime::from_millis(time))
            .source(AxisSource::Wheel)
            .value(axis, steps * 15.0)
            .v120(axis, (steps * 120.0) as i32);
        let pointer = self.seat.get_pointer().unwrap();
        pointer.axis(self, frame);
        pointer.frame(self);
    }

    pub fn keyboard_focus(&mut self, key: Key, focused: bool) {
        let Some(root) = self
            .adapter
            .toplevel(key)
            .map(|t| t.surface.wl_surface().clone())
        else {
            return;
        };
        let keyboard = self.seat.get_keyboard().unwrap();
        let current_in = keyboard
            .current_focus()
            .is_some_and(|s| self.toplevel_of(&s) == Some(key));
        if focused {
            // A menu of this window keeps the keys.
            if !current_in {
                keyboard.set_focus(self, Some(root), SERIAL_COUNTER.next_serial());
            }
        } else if current_in {
            // Only if the keys are still ours: deactivating a window that
            // already lost them must not take them from the new one.
            keyboard.set_focus(self, None, SERIAL_COUNTER.next_serial());
        }
    }

    pub fn keyboard_key(&mut self, key: Key, time: u32, code: u32, pressed: bool) {
        let keyboard = self.seat.get_keyboard().unwrap();
        let current_in = keyboard
            .current_focus()
            .is_some_and(|s| self.toplevel_of(&s) == Some(key));
        if !current_in {
            self.keyboard_focus(key, true);
        }
        let state = if pressed {
            KeyState::Pressed
        } else {
            KeyState::Released
        };
        keyboard.input::<(), _>(
            self,
            Keycode::new(code + 8),
            state,
            SERIAL_COUNTER.next_serial(),
            InputTime::from_millis(time),
            |_, _, _| FilterResult::Forward,
        );
    }

    /// xdg_popup.grab: the topmost grabbing popup of the focused window
    /// gets the keys.
    fn popup_keyboard(&mut self, popup: &PopupSurface, toplevel: Key) {
        let keyboard = self.seat.get_keyboard().unwrap();
        let current = keyboard.current_focus();
        if current
            .as_ref()
            .is_none_or(|s| self.toplevel_of(s) == Some(toplevel))
        {
            keyboard.set_focus(
                self,
                Some(popup.wl_surface().clone()),
                SERIAL_COUNTER.next_serial(),
            );
        }
    }

    /// A popup unmapped: if it had the keys, they go back to its parent.
    fn popup_hidden(&mut self, popup: &PopupSurface) {
        let keyboard = self.seat.get_keyboard().unwrap();
        if keyboard.current_focus().as_ref() == Some(popup.wl_surface())
            && let Some(parent) = popup.get_parent_surface()
        {
            keyboard.set_focus(self, Some(parent), SERIAL_COUNTER.next_serial());
        }
    }
}

// ---------------------------------------------------------------------------
// Smithay handlers
// ---------------------------------------------------------------------------

impl CompositorHandler for KoanState {
    fn compositor_state(&mut self) -> &mut CompositorState {
        &mut self.compositor_state
    }

    fn client_compositor_state<'a>(&self, client: &'a Client) -> &'a CompositorClientState {
        &client.get_data::<ClientState>().unwrap().compositor_state
    }

    fn commit(&mut self, surface: &WlSurface) {
        on_commit_buffer_handler::<Self>(surface);
        self.popups.commit(surface);
        // A synchronized subsurface shows with its parent's commit.
        if is_sync_subsurface(surface) {
            return;
        }
        let root = root_of(surface);
        if let Some(key) = self.adapter.toplevel_by_surface(&root).map(|t| t.key) {
            self.toplevel_commit(key);
        } else if let Some(key) = self.adapter.popup_by_surface(&root).map(|p| p.key) {
            self.popup_commit(key);
        }
    }
}

impl BufferHandler for KoanState {
    fn buffer_destroyed(&mut self, _buffer: &WlBuffer) {}
}

impl DmabufHandler for KoanState {
    fn dmabuf_state(&mut self) -> &mut DmabufState {
        &mut self.dmabuf_state
    }

    fn dmabuf_imported(&mut self, _global: &DmabufGlobal, dmabuf: Dmabuf, notifier: ImportNotifier) {
        // Refused here (a tiled buffer, a format pixman lacks) the client
        // learns it at once and allocates again, instead of a broken frame.
        match self.renderer.import_dmabuf(&dmabuf, None) {
            Ok(_) => {
                let _ = notifier.successful::<KoanState>();
            }
            Err(err) => {
                log::debug!("koan: dmabuf refused: {err}");
                notifier.failed();
            }
        }
    }
}

impl ShmHandler for KoanState {
    fn shm_state(&self) -> &ShmState {
        &self.shm_state
    }
}

impl XdgShellHandler for KoanState {
    fn xdg_shell_state(&mut self) -> &mut XdgShellState {
        &mut self.xdg_shell_state
    }

    fn new_toplevel(&mut self, surface: ToplevelSurface) {
        let pid = self.client_pid(surface.wl_surface());
        let key = self.adapter.add_toplevel(surface, pid);
        log::info!("koan: new toplevel {key:#x} (pid {pid})");
    }

    fn new_popup(&mut self, surface: PopupSurface, positioner: PositionerState) {
        surface.with_pending_state(|s| s.geometry = positioner.get_geometry());
        if let Err(err) = self.popups.track_popup(PopupKind::Xdg(surface.clone())) {
            log::error!("koan: cannot track a popup: {err}");
        }
        self.adapter.add_popup(surface);
    }

    fn grab(&mut self, surface: PopupSurface, _seat: WlSeat, _serial: Serial) {
        let Some(p) = self.adapter.popup_by_surface(surface.wl_surface()) else {
            return;
        };
        p.grabbing = true;
        if p.shown
            && let Some((toplevel, _)) = self.adapter.popup_place(&surface)
        {
            self.popup_keyboard(&surface, toplevel);
        }
    }

    fn reposition_request(
        &mut self,
        surface: PopupSurface,
        positioner: PositionerState,
        token: u32,
    ) {
        surface.with_pending_state(|s| {
            s.geometry = positioner.get_geometry();
            s.positioner = positioner;
        });
        surface.send_repositioned(token);
        let _ = surface.send_configure();
    }

    fn maximize_request(&mut self, surface: ToplevelSurface) {
        self.state_request(&surface, 1, -1);
    }

    fn unmaximize_request(&mut self, surface: ToplevelSurface) {
        self.state_request(&surface, 0, -1);
    }

    fn fullscreen_request(&mut self, surface: ToplevelSurface, _output: Option<WlOutput>) {
        self.state_request(&surface, -1, 1);
    }

    fn unfullscreen_request(&mut self, surface: ToplevelSurface) {
        self.state_request(&surface, -1, 0);
    }

    fn minimize_request(&mut self, surface: ToplevelSurface) {
        if let Some(key) = self
            .adapter
            .toplevel_by_surface(surface.wl_surface())
            .map(|t| t.key)
        {
            self.adapter.request_minimize(key);
        }
    }

    fn toplevel_destroyed(&mut self, surface: ToplevelSurface) {
        let root = surface.wl_surface().clone();
        self.frame_pending.retain(|s| s != &root);
        if let Some(key) = self.adapter.toplevel_by_surface(&root).map(|t| t.key) {
            self.adapter.destroy_toplevel(key);
        }
    }

    fn popup_destroyed(&mut self, surface: PopupSurface) {
        self.popup_hidden(&surface);
        self.frame_pending.retain(|s| s != surface.wl_surface());
        self.adapter.destroy_popup(surface.wl_surface());
    }

    fn title_changed(&mut self, surface: ToplevelSurface) {
        self.update_info(&surface);
    }

    fn app_id_changed(&mut self, surface: ToplevelSurface) {
        self.update_info(&surface);
    }
}

impl KoanState {
    /// xdg-shell requires a configure in reply to a state request, even
    /// when the state is kept: app_server answers, or the current state
    /// is sent here when nobody decides.
    fn state_request(&mut self, surface: &ToplevelSurface, maximized: i32, fullscreen: i32) {
        let Some(key) = self
            .adapter
            .toplevel_by_surface(surface.wl_surface())
            .map(|t| t.key)
        else {
            return;
        };
        if !self.adapter.request_state(key, maximized, fullscreen)
            && surface.is_initial_configure_sent()
        {
            surface.send_configure();
        }
    }
}

impl SeatHandler for KoanState {
    type KeyboardFocus = WlSurface;
    type PointerFocus = WlSurface;
    type TouchFocus = WlSurface;

    fn seat_state(&mut self) -> &mut SeatState<KoanState> {
        &mut self.seat_state
    }

    fn cursor_image(&mut self, _seat: &Seat<Self>, _image: CursorImageStatus) {}

    fn focus_changed(&mut self, seat: &Seat<Self>, focused: Option<&WlSurface>) {
        let client = focused.and_then(|s| self.dh.get_client(s.id()).ok());
        set_data_device_focus(&self.dh, seat, client);
    }
}

impl SelectionHandler for KoanState {
    type SelectionUserData = ();
}

impl DataDeviceHandler for KoanState {
    fn data_device_state(&mut self) -> &mut DataDeviceState {
        &mut self.data_device_state
    }
}

impl DndGrabHandler for KoanState {}

impl WaylandDndGrabHandler for KoanState {
    fn dnd_requested<S: Source>(
        &mut self,
        source: S,
        _icon: Option<WlSurface>,
        _seat: Seat<Self>,
        _serial: Serial,
        _type: GrabType,
    ) {
        // Drag and drop between Wayland and native windows is not ported.
        source.cancel();
    }
}

impl OutputHandler for KoanState {}

// Pointer constraints are not offered (no global); Smithay's seat needs
// the trait.
impl PointerConstraintsHandler for KoanState {}

impl FractionalScaleHandler for KoanState {
    fn new_fractional_scale(&mut self, surface: WlSurface) {
        let exact = backend::mode().exact_scale();
        with_states(&surface, |states| {
            with_fractional_scale(states, |fs| fs.set_preferred_scale(exact));
        });
    }
}

impl XdgDecorationHandler for KoanState {
    fn new_decoration(&mut self, toplevel: ToplevelSurface) {
        server_side(&toplevel);
    }

    fn request_mode(&mut self, toplevel: ToplevelSurface, _mode: DecorationMode) {
        server_side(&toplevel);
    }

    fn unset_mode(&mut self, toplevel: ToplevelSurface) {
        server_side(&toplevel);
    }

    fn decoration_destroyed(&mut self, _toplevel: ToplevelSurface) {}
}

/// app_server draws the frame of every window.
fn server_side(toplevel: &ToplevelSurface) {
    toplevel.with_pending_state(|s| s.decoration_mode = Some(DecorationMode::ServerSide));
    if toplevel.is_initial_configure_sent() {
        toplevel.send_pending_configure();
    }
}

impl KdeDecorationHandler for KoanState {
    fn kde_decoration_state(&self) -> &KdeDecorationState {
        &self.kde_decoration_state
    }
}

delegate_dispatch2!(KoanState);
