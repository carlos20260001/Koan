//! app_server's `Window` (src/servers/app/Window.cpp) in Rust: a window's
//! place on the desktop and its view tree.
//!
//! A port, begun: frame, look, feel, flags, workspaces, show level, size
//! limits, the top view, and the update sessions (what the client is asked
//! to redraw: `_UPDATE_`, `BeginUpdate()`, `EndUpdate()`, and the region
//! drawing may touch meanwhile). The decorator, resizing and moving,
//! minimizing and the rest come later. Without a decorator the size limits
//! are the C++ Window's defaults.
//!
//! [`DesktopWindows`] is what a window asks of its desktop (adding,
//! showing, hiding, drawing): as-desktop implements it, so ServerWindow and
//! ServerApp reach their desktop without depending on it.

use as_drawing_engine::DrawingEngine;
use as_view::View;
use be_message::{Message, Target};
use be_region::Region;
use be_wire::BRect;
use std::sync::{Arc, Mutex, MutexGuard};

/// `kMaxWindowCoordinate` (Window.h).
pub const MAX_WINDOW_COORDINATE: f32 = 1_048_576.0;

/// `limit_window_coordinate()` (Window.h).
pub fn limit_window_coordinate(value: f32) -> f32 {
	if value.is_nan() {
		0.0
	} else {
		value.clamp(-MAX_WINDOW_COORDINATE, MAX_WINDOW_COORDINATE)
	}
}

#[derive(Debug)]
pub struct Window {
	/// The window's id on its desktop (its ServerWindow's port).
	pub id: i32,
	pub title: String,
	pub frame: BRect,
	pub look: u32,
	pub feel: u32,
	pub flags: u32,
	pub workspaces: u32,
	/// `SetShowLevel()`: shown while 0 or below.
	pub show_level: i32,
	pub min_width: i32,
	pub max_width: i32,
	pub min_height: i32,
	pub max_height: i32,
	pub top_view: Option<View>,
	/// Where `_UPDATE_` goes: the `BWindow`'s looper and handler.
	pub client: Option<ClientTarget>,
	/// Update sessions (screen coordinates): the dirty region waiting for
	/// the client, and the one it is drawing.
	pub updates: Updates,
}

/// The `BWindow` a window's messages go to.
#[derive(Debug, Clone, Copy)]
pub struct ClientTarget {
	pub looper_port: i32,
	pub team: i32,
	pub token: i32,
}

/// `_UPDATE_` ('_UPD'): asks the client to redraw.
pub const UPDATE: u32 = u32::from_be_bytes(*b"_UPD");

/// Window.cpp's update state.
#[derive(Debug, Default)]
pub struct Updates {
	/// `fUpdatesEnabled`: off until the client enables them.
	pub enabled: bool,
	/// `fUpdateRequested`: an `_UPDATE_` is out.
	pub requested: bool,
	/// `fInUpdate`: between `AS_BEGIN_UPDATE` and `AS_END_UPDATE`.
	pub in_update: bool,
	/// The pending session's dirty region.
	pub pending: Region,
	/// The current session's dirty region.
	pub current: Region,
}

impl Window {
	/// `Window(frame, title, look, feel, flags, workspaces, ...)`.
	pub fn new(
		id: i32,
		title: &str,
		frame: BRect,
		look: u32,
		feel: u32,
		flags: u32,
		workspaces: u32,
	) -> Self {
		Window {
			id,
			title: title.to_string(),
			frame,
			look,
			feel,
			flags,
			workspaces,
			show_level: 1,
			min_width: 1,
			max_width: 32768,
			min_height: 1,
			max_height: 32768,
			top_view: None,
			client: None,
			updates: Updates::default(),
		}
	}

	/// `_SendUpdateMessage()`.
	fn send_update_message(&mut self) {
		if !self.updates.enabled {
			return;
		}
		let Some(client) = self.client else { return };
		let mut message = Message::new(UPDATE);
		// If sending fails, the dirty region keeps growing until a send
		// works.
		if message
			.send(
				client.looper_port,
				client.team,
				client.token,
				Some(0),
				false,
				Target::default(),
			)
			.is_ok()
		{
			self.updates.requested = true;
		}
	}

	/// `_TransferToUpdateSession()`: `dirty` (screen coordinates) waits for
	/// the client, which is told unless it was already.
	pub fn transfer_to_update_session(&mut self, dirty: &Region) {
		if dirty.is_empty() {
			return;
		}
		self.updates.pending.include(dirty);
		if !self.updates.requested {
			self.send_update_message();
		}
	}

	/// `EnableUpdateRequests()`.
	pub fn enable_updates(&mut self) {
		self.updates.enabled = true;
		if !self.updates.requested && !self.updates.pending.is_empty() {
			self.send_update_message();
		}
	}

	/// `DisableUpdateRequests()`.
	pub fn disable_updates(&mut self) {
		self.updates.enabled = false;
	}

	/// `BeginUpdate()`: the pending session becomes the current one. Its
	/// dirty region within `visible` (the window's drawable content), or
	/// `None` if no update was requested.
	pub fn begin_update(&mut self, visible: &Region) -> Option<Region> {
		if !self.updates.requested {
			eprintln!("Window::BeginUpdate() - no update requested!");
			return None;
		}
		self.updates.current = core::mem::take(&mut self.updates.pending);
		self.updates.in_update = true;
		let mut dirty = self.updates.current.clone();
		dirty.intersect_with(visible);
		Some(dirty)
	}

	/// `EndUpdate()`.
	pub fn end_update(&mut self) {
		if self.updates.in_update {
			self.updates.current.make_empty();
			self.updates.in_update = false;
		}
		if !self.updates.pending.is_empty() {
			self.send_update_message();
		} else {
			self.updates.requested = false;
		}
	}

	/// `GetEffectiveDrawingRegion()`'s part: while an update waits, drawing
	/// stays out of what the client will redraw anyway; during one, it is
	/// kept to what is being redrawn.
	pub fn restrict_drawing(&self, region: &mut Region) {
		if self.updates.requested && !self.updates.in_update {
			region.exclude(&self.updates.pending);
		} else if self.updates.in_update {
			region.intersect_with(&self.updates.current);
		}
	}

	/// `GetSizeLimits()`.
	pub fn size_limits(&self) -> (i32, i32, i32, i32) {
		(
			self.min_width,
			self.max_width,
			self.min_height,
			self.max_height,
		)
	}
}

/// A window shared between its ServerWindow and its desktop. Lock order:
/// the desktop's lock before a window's; a ServerWindow does not call its
/// desktop while it holds its window's lock.
pub type SharedWindow = Arc<Mutex<Window>>;

pub fn lock(window: &SharedWindow) -> MutexGuard<'_, Window> {
	window.lock().unwrap_or_else(|e| e.into_inner())
}

/// What a window asks of its desktop (Desktop.cpp's window management).
pub trait DesktopWindows: Send + Sync {
	/// `AddWindow()`: hidden, in front of the others.
	fn add_window(&self, window: SharedWindow);
	/// `RemoveWindow()`.
	fn remove_window(&self, id: i32);
	/// `ShowWindow()`.
	fn show_window(&self, id: i32);
	/// `HideWindow()`.
	fn hide_window(&self, id: i32);
	/// The window's visible region, in screen coordinates (empty while
	/// hidden or covered).
	fn visible_region(&self, id: i32) -> Region;
	/// Draws into the frame buffer, clipped to `clipping` (screen
	/// coordinates) inside the window's visible region. Does nothing when
	/// the desktop has no frame buffer.
	fn draw(&self, id: i32, clipping: &Region, draw: &mut dyn FnMut(&mut DrawingEngine<'_>));
	/// Whether drawing reaches pixels (there is a frame buffer).
	fn can_draw(&self) -> bool;
	/// Draws the backgrounds (view colors) of the window's views within
	/// `region` (screen coordinates), as `View::Draw()` does when an update
	/// begins.
	fn draw_background(&self, id: i32, region: &Region);
}
