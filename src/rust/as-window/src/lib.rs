//! app_server's `Window` (src/servers/app/Window.cpp) in Rust: a window's
//! place on the desktop and its view tree.
//!
//! A port, begun: frame, look, feel, flags, workspaces, show level, size
//! limits and the top view. The decorator, resizing and moving, update
//! sessions, minimizing and the rest come later. Without a decorator the
//! size limits are the C++ Window's defaults.
//!
//! [`DesktopWindows`] is what a window asks of its desktop (adding,
//! showing, hiding, drawing): as-desktop implements it, so ServerWindow and
//! ServerApp reach their desktop without depending on it.

use as_drawing_engine::DrawingEngine;
use as_view::View;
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
}
