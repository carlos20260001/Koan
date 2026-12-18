//! The window adapter: xdg toplevels and popups as app_server windows
//! (`include/koan_adapter.h`).
//!
//! Records live on the Wayland thread. app_server gets keys (counter
//! values never reused) instead of Smithay objects, and frames composed
//! into Koan-owned memory. Callbacks only queue commands; the answers
//! (`WINDOW_READY`, `POPUP_READY`, configures, input) come back through
//! [`crate::server::KoanState::process_command`].

use std::{cell::RefCell, collections::HashMap, ffi::CString};

use smithay::{
    desktop::{PopupKind, PopupManager, Window, find_popup_root_surface},
    reexports::wayland_server::protocol::wl_surface::WlSurface,
    utils::{Logical, Point, Rectangle},
    wayland::shell::xdg::{PopupSurface, ToplevelSurface},
};

use crate::{
    compose::{DmabufFrame, Frame},
    ffi::{self, NativeWindow},
};

/// A handle app_server holds for a toplevel or popup.
pub type Key = usize;

/// What app_server may read about a toplevel during a callback
/// (`koan_toplevel_get_*()`). Separate from the records, which are
/// borrowed while callbacks run.
#[derive(Default)]
pub struct ToplevelInfo {
    pub title: Option<CString>,
    pub app_id: Option<CString>,
    pub pid: i32,
}

thread_local! {
    pub static INFO: RefCell<HashMap<Key, ToplevelInfo>> = RefCell::new(HashMap::new());
}

fn c_string(s: Option<String>) -> Option<CString> {
    s.map(|s| CString::new(s.replace('\0', "")).unwrap_or_default())
}

pub fn set_info(key: Key, title: Option<String>, app_id: Option<String>, pid: i32) {
    INFO.with_borrow_mut(|info| {
        info.insert(
            key,
            ToplevelInfo {
                title: c_string(title),
                app_id: c_string(app_id),
                pid,
            },
        );
    });
}

/// A frame waiting for its native window, or a frame's answer state.
pub struct PendingFrame {
    pub frame: Frame,
    pub acked: (i32, i32),
}

pub struct Toplevel {
    pub key: Key,
    pub surface: ToplevelSurface,
    pub window: Window,
    /// app_server's window, from `WINDOW_READY` on.
    pub native: Option<NativeWindow>,
    pub mapped: bool,
    pub create_pending: bool,
    /// State requests made while the window was being created: 1 enter,
    /// 0 leave, -1 none.
    pub deferred_maximized: i32,
    pub deferred_fullscreen: i32,
    pub pending_frame: Option<PendingFrame>,
    /// Signature of the last composed tree (`compose::signature`).
    pub composed: Option<u64>,
}

pub struct Popup {
    pub key: Key,
    pub surface: PopupSurface,
    pub native: Option<NativeWindow>,
    pub create_pending: bool,
    /// app_server had no window for it: do not ask again until remapped.
    pub failed: bool,
    /// Shown (create_popup sent) for the current mapping.
    pub shown: bool,
    /// The client asked for a grab (menus).
    pub grabbing: bool,
    pub position: Point<i32, Logical>,
    pub pending_frame: Option<Frame>,
    pub composed: Option<u64>,
}

#[derive(Default)]
pub struct Adapter {
    pub toplevels: Vec<Toplevel>,
    pub popups: Vec<Popup>,
    /// Keys whose window app_server is still creating although the
    /// toplevel or popup is gone: its READY destroys the window.
    orphans: Vec<Key>,
    next_key: Key,
}

impl Adapter {
    pub fn new_key(&mut self) -> Key {
        // Non-null, aligned like a pointer, never reused.
        self.next_key += 16;
        0x1000 + self.next_key
    }

    pub fn toplevel(&self, key: Key) -> Option<&Toplevel> {
        self.toplevels.iter().find(|t| t.key == key)
    }

    pub fn toplevel_mut(&mut self, key: Key) -> Option<&mut Toplevel> {
        self.toplevels.iter_mut().find(|t| t.key == key)
    }

    pub fn toplevel_by_surface(&mut self, surface: &WlSurface) -> Option<&mut Toplevel> {
        self.toplevels
            .iter_mut()
            .find(|t| t.surface.wl_surface() == surface)
    }

    pub fn popup_mut(&mut self, key: Key) -> Option<&mut Popup> {
        self.popups.iter_mut().find(|p| p.key == key)
    }

    pub fn popup_by_surface(&mut self, surface: &WlSurface) -> Option<&mut Popup> {
        self.popups
            .iter_mut()
            .find(|p| p.surface.wl_surface() == surface)
    }

    pub fn add_toplevel(&mut self, surface: ToplevelSurface, pid: i32) -> Key {
        let key = self.new_key();
        let window = Window::new_wayland_window(surface.clone());
        set_info(key, None, None, pid);
        self.toplevels.push(Toplevel {
            key,
            surface,
            window,
            native: None,
            mapped: false,
            create_pending: false,
            deferred_maximized: -1,
            deferred_fullscreen: -1,
            pending_frame: None,
            composed: None,
        });
        key
    }

    pub fn add_popup(&mut self, surface: PopupSurface) -> Key {
        let key = self.new_key();
        self.popups.push(Popup {
            key,
            surface,
            native: None,
            create_pending: false,
            failed: false,
            shown: false,
            grabbing: false,
            position: (0, 0).into(),
            pending_frame: None,
            composed: None,
        });
        key
    }

    /// The content box of a toplevel in root-surface coordinates: the
    /// xdg window geometry clamped to the tree. Pointer positions from
    /// app_server are relative to its origin.
    pub fn window_box(toplevel: &Toplevel) -> Rectangle<i32, Logical> {
        toplevel.window.geometry()
    }

    // ---- toplevel lifecycle ------------------------------------------------

    /// The root got its first buffer (or a buffer after an unmap).
    pub fn map(&mut self, key: Key) {
        let Some(t) = self.toplevel_mut(key) else {
            return;
        };
        t.mapped = true;
        t.composed = None;
        if let Some(window) = t.native {
            ffi::native().set_visibility(window, true);
            return;
        }
        if t.create_pending {
            return;
        }
        let size = Self::window_box(t).size;
        let (w, h) = if size.w > 0 && size.h > 0 {
            (size.w, size.h)
        } else {
            (640, 480)
        };
        t.create_pending = true;
        log::info!("koan: toplevel {key:#x} mapped, {w}x{h}");
        ffi::native().create_window(key, w, h);
    }

    /// The root lost its buffer: hide, keep the window for a remap.
    pub fn unmap(&mut self, key: Key) {
        let Some(t) = self.toplevel_mut(key) else {
            return;
        };
        if let Some(window) = t.native {
            ffi::native().set_visibility(window, false);
        }
        t.mapped = false;
        t.composed = None;
        t.pending_frame = None;
    }

    pub fn destroy_toplevel(&mut self, key: Key) {
        let Some(i) = self.toplevels.iter().position(|t| t.key == key) else {
            return;
        };
        let t = self.toplevels.remove(i);
        if let Some(window) = t.native {
            ffi::native().destroy_window(window);
        } else if t.create_pending {
            self.orphans.push(key);
        }
        INFO.with_borrow_mut(|info| info.remove(&key));
        log::info!("koan: toplevel {key:#x} destroyed");
    }

    /// Hand a composed frame to app_server, or keep it until the window
    /// exists.
    pub fn deliver(&mut self, key: Key, frame: Frame, acked: (i32, i32)) {
        let Some(t) = self.toplevel_mut(key) else {
            return;
        };
        match t.native {
            Some(window) => ffi::native().set_buffer(window, frame, acked),
            None => t.pending_frame = Some(PendingFrame { frame, acked }),
        }
    }

    /// Hand a client's dmabuf to app_server as the frame; `Err` gives it
    /// back when it cannot go that way (no native window yet, or an
    /// app_server without dmabuf frames): the caller composes instead.
    pub fn deliver_dmabuf(
        &mut self,
        key: Key,
        frame: DmabufFrame,
        acked: (i32, i32),
    ) -> Result<(), DmabufFrame> {
        let Some(t) = self.toplevel_mut(key) else {
            return Ok(());
        };
        match t.native {
            Some(window) => {
                t.pending_frame = None;
                ffi::native().set_dmabuf(window, frame, acked)
            }
            None => Err(frame),
        }
    }

    pub fn title_changed(&mut self, key: Key, title: Option<String>) {
        let Some(t) = self.toplevel(key) else { return };
        if let Some(window) = t.native {
            ffi::native().set_title(window, title.as_deref().unwrap_or(""));
        }
    }

    /// A state request; answered by app_server, or later if its window is
    /// being created. false: nobody decides, the caller answers with the
    /// current state.
    pub fn request_state(&mut self, key: Key, maximized: i32, fullscreen: i32) -> bool {
        let native = ffi::native();
        let Some(t) = self.toplevel_mut(key) else {
            return false;
        };
        if !native.has_request_state() {
            return false;
        }
        if let Some(window) = t.native {
            native.request_state(window, maximized, fullscreen);
            return true;
        }
        if t.create_pending {
            if maximized >= 0 {
                t.deferred_maximized = maximized;
            }
            if fullscreen >= 0 {
                t.deferred_fullscreen = fullscreen;
            }
            return true;
        }
        false
    }

    pub fn request_minimize(&mut self, key: Key) {
        if let Some(window) = self.toplevel(key).and_then(|t| t.native) {
            ffi::native().request_minimize(window);
        }
    }

    /// `KOAN_CMD_WINDOW_READY`.
    pub fn window_ready(&mut self, key: Key, window: Option<NativeWindow>) {
        if let Some(i) = self.orphans.iter().position(|&k| k == key) {
            self.orphans.remove(i);
            if let Some(window) = window {
                ffi::native().destroy_window(window);
            }
            return;
        }
        let native = ffi::native();
        let Some(t) = self.toplevel_mut(key) else {
            return;
        };
        t.create_pending = false;
        t.native = window;
        let Some(window) = window else {
            log::error!("koan: app_server made no window for toplevel {key:#x}");
            return;
        };
        if t.deferred_maximized >= 0 || t.deferred_fullscreen >= 0 {
            native.request_state(window, t.deferred_maximized, t.deferred_fullscreen);
        }
        t.deferred_maximized = -1;
        t.deferred_fullscreen = -1;
        if let Some(title) = INFO.with_borrow(|info| {
            info.get(&key)
                .and_then(|i| i.title.as_ref())
                .map(|t| t.to_string_lossy().into_owned())
        }) {
            native.set_title(window, &title);
        }
        if t.mapped {
            native.set_visibility(window, true);
            if let Some(p) = t.pending_frame.take() {
                native.set_buffer(window, p.frame, p.acked);
            }
        }
    }

    // ---- popups ------------------------------------------------------------

    /// The popup's top-left in its toplevel's window-content coordinates,
    /// and that toplevel's key.
    pub fn popup_place(&self, popup: &PopupSurface) -> Option<(Key, Point<i32, Logical>)> {
        let kind = PopupKind::Xdg(popup.clone());
        let root = find_popup_root_surface(&kind).ok()?;
        let t = self
            .toplevels
            .iter()
            .find(|t| t.surface.wl_surface() == &root)?;
        let (_, offset) = PopupManager::popups_for_surface(&root)
            .find(|(p, _)| p.wl_surface() == popup.wl_surface())?;
        Some((t.key, offset))
    }

    /// Show a mapped popup (once per mapping) or move it.
    pub fn popup_show(
        &mut self,
        key: Key,
        toplevel: Key,
        position: Point<i32, Logical>,
        size: (i32, i32),
    ) {
        let native = ffi::native();
        let Some(p) = self.popup_mut(key) else { return };
        if p.shown {
            if p.position != position {
                p.position = position;
                if let Some(window) = p.native {
                    native.move_popup(window, position.x, position.y);
                }
            }
            return;
        }
        if p.failed || !native.has_create_popup() {
            return;
        }
        p.shown = true;
        p.position = position;
        p.create_pending = true;
        native.create_popup(key, toplevel, position.x, position.y, size.0, size.1);
    }

    pub fn popup_deliver(&mut self, key: Key, frame: Frame) {
        let Some(p) = self.popup_mut(key) else { return };
        match p.native {
            Some(window) => ffi::native().set_buffer(window, frame, (0, 0)),
            None => p.pending_frame = Some(frame),
        }
    }

    /// Unmapped: its window goes; a remap makes a new one.
    pub fn popup_hide(&mut self, key: Key) {
        let Some(p) = self.popup_mut(key) else { return };
        let (native, pending) = (p.native.take(), p.create_pending);
        p.shown = false;
        p.failed = false;
        p.create_pending = false;
        p.pending_frame = None;
        p.composed = None;
        if let Some(window) = native {
            ffi::native().destroy_window(window);
        } else if pending {
            // The READY still on its way belongs to the old mapping.
            self.orphans.push(key);
            // The popup keeps living under a new key.
            let new_key = self.new_key();
            if let Some(p) = self.popup_mut(key) {
                p.key = new_key;
            }
        }
    }

    /// The popup's surface is gone (hiding it may have rekeyed it, so it
    /// is found by surface).
    pub fn destroy_popup(&mut self, surface: &WlSurface) {
        if let Some(key) = self.popup_by_surface(surface).map(|p| p.key) {
            self.popup_hide(key);
        }
        self.popups.retain(|p| p.surface.wl_surface() != surface);
    }

    /// `KOAN_CMD_POPUP_READY`.
    pub fn popup_ready(&mut self, key: Key, window: Option<NativeWindow>) {
        if let Some(i) = self.orphans.iter().position(|&k| k == key) {
            self.orphans.remove(i);
            if let Some(window) = window {
                ffi::native().destroy_window(window);
            }
            return;
        }
        let Some(p) = self.popup_mut(key) else { return };
        p.create_pending = false;
        let Some(window) = window else {
            p.failed = true;
            p.pending_frame = None;
            return;
        };
        p.native = Some(window);
        if let Some(frame) = p.pending_frame.take() {
            ffi::native().set_buffer(window, frame, (0, 0));
        }
    }

    /// Popups to dismiss: every grabbing one, or those of one toplevel.
    pub fn grabbing_popups(&self, toplevel: Option<Key>) -> Vec<PopupSurface> {
        self.popups
            .iter()
            .filter(|p| p.grabbing)
            .filter(|p| match toplevel {
                None => true,
                Some(t) => self.popup_place(&p.surface).is_some_and(|(k, _)| k == t),
            })
            .map(|p| p.surface.clone())
            .collect()
    }
}
