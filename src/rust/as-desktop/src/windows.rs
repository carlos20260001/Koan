//! Desktop.cpp's window management: the windows of the (single, so far)
//! workspace, front to back, their visible regions, and the frame buffer
//! they are drawn into.

use as_bitmap_drawing_engine::{BitmapDrawingEngine, B_RGBA32};
use as_drawing_engine::DrawingEngine;
use as_view::pixels;
use as_window::{lock, DesktopWindows, SharedWindow};
use be_region::Region;
use be_wire::{clipping_rect, rgb_color};
use std::sync::Mutex;

struct Record {
	id: i32,
	window: SharedWindow,
	shown: bool,
	visible: Region,
}

struct Inner {
	screen: clipping_rect,
	/// Front first.
	records: Vec<Record>,
	/// The part of the screen no window covers.
	background: Region,
	frame_buffer: Option<BitmapDrawingEngine>,
	desktop_color: rgb_color,
}

/// The desktop's windows; what ServerWindows reach as `DesktopWindows`.
pub struct Windows {
	inner: Mutex<Inner>,
}

// SAFETY: the frame buffer is only touched under the mutex.
unsafe impl Send for Windows {}
unsafe impl Sync for Windows {}

impl Windows {
	/// A screen of `width` x `height`, drawn into a frame buffer of its own
	/// if `draw` (which needs gFontManager running).
	pub fn new(width: i32, height: i32, desktop_color: rgb_color, draw: bool) -> Self {
		let screen = clipping_rect {
			left: 0,
			top: 0,
			right: width - 1,
			bottom: height - 1,
		};
		let frame_buffer = draw.then(|| {
			let mut engine = BitmapDrawingEngine::new(B_RGBA32).expect("frame buffer");
			engine.set_size(width, height).expect("frame buffer size");
			engine
		});
		let windows = Windows {
			inner: Mutex::new(Inner {
				screen,
				records: Vec::new(),
				background: Region::from_rect(screen),
				frame_buffer,
				desktop_color,
			}),
		};
		let all = Region::from_rect(screen);
		windows.lock().repaint(&all);
		windows
	}

	fn lock(&self) -> std::sync::MutexGuard<'_, Inner> {
		self.inner.lock().unwrap_or_else(|e| e.into_inner())
	}

	/// The frame buffer's pixels (B, G, R, A), if there is one.
	pub fn pixels(&self) -> Option<as_bitmap_drawing_engine::Pixels> {
		let mut inner = self.lock();
		let (w, h) = (inner.screen.right + 1, inner.screen.bottom + 1);
		inner
			.frame_buffer
			.as_mut()
			.and_then(|fb| fb.export(w, h, B_RGBA32).ok())
	}

	/// The windows' ids, front first, and whether each is shown.
	pub fn stacking(&self) -> Vec<(i32, bool)> {
		self.lock()
			.records
			.iter()
			.map(|r| (r.id, r.shown))
			.collect()
	}

	/// Writes the frame buffer as a binary PPM, when `VOS_RUST_AS_DUMP`
	/// names a file (for checking a target run).
	fn dump_if_asked(&self) {
		let Ok(path) = std::env::var("VOS_RUST_AS_DUMP") else {
			return;
		};
		let Some(pixels) = self.pixels() else { return };
		let mut out = format!("P6\n{} {}\n255\n", pixels.width, pixels.height).into_bytes();
		for y in 0..pixels.height {
			for x in 0..pixels.width {
				let [b, g, r, _] = pixels.at(x, y);
				out.extend_from_slice(&[r, g, b]);
			}
		}
		let tmp = format!("{path}.tmp");
		if std::fs::write(&tmp, out).is_ok() {
			let _ = std::fs::rename(tmp, path);
		}
	}
}

fn frame_pixels(window: &SharedWindow) -> clipping_rect {
	pixels(lock(window).frame)
}

impl Inner {
	/// `_RebuildClippingForAllWindows()`: front to back, each shown window
	/// gets what of its frame the ones in front leave.
	fn rebuild_clipping(&mut self) {
		let mut available = Region::from_rect(self.screen);
		for record in &mut self.records {
			if record.shown {
				let frame = Region::from_rect(frame_pixels(&record.window));
				let mut visible = frame.clone();
				visible.intersect_with(&available);
				available.exclude(&frame);
				record.visible = visible;
			} else {
				record.visible.make_empty();
			}
		}
		self.background = available;
	}

	/// What `MarkDirty()` and `_TriggerWindowRedrawing()` do with a
	/// region a change exposed: the background is cleared with the desktop
	/// color; each window's part gets its views' colors at once (its
	/// "expose" region) and goes to its update session, which asks the
	/// client to redraw it.
	fn repaint(&mut self, dirty: &Region) {
		let mut background = self.background.clone();
		background.intersect_with(dirty);
		if let Some(fb) = self.frame_buffer.as_mut() {
			if !background.is_empty() {
				let mut engine = fb.engine();
				if engine.lock_parallel() {
					engine.constrain_clipping(&background);
					engine.fill_region_color(&background, self.desktop_color);
					engine.unlock_parallel();
				}
			}
		}
		let shown: Vec<(SharedWindow, Region)> = self
			.records
			.iter()
			.filter(|r| r.shown)
			.map(|r| {
				let mut area = r.visible.clone();
				area.intersect_with(dirty);
				(r.window.clone(), area)
			})
			.filter(|(_, area)| !area.is_empty())
			.collect();
		for (window, area) in shown {
			self.paint_views(&window, &area);
			lock(&window).transfer_to_update_session(&area);
		}
	}

	/// Fills `area` (screen coordinates) of `window` with its views' view
	/// colors (`View::Draw()` of the backgrounds).
	fn paint_views(&mut self, window: &SharedWindow, area: &Region) {
		let Some(fb) = self.frame_buffer.as_mut() else {
			return;
		};
		let mut engine = fb.engine();
		if !engine.lock_parallel() {
			return;
		}
		let window = lock(window);
		if let Some(top) = window.top_view.as_ref() {
			let mut views = Vec::new();
			top.walk(Default::default(), &mut views);
			for (view, _) in views {
				let Some(mut clip) = top.clipping(view.token()) else {
					continue;
				};
				clip.offset_by(window.frame.left as i32, window.frame.top as i32);
				clip.intersect_with(area);
				if !clip.is_empty() {
					engine.constrain_clipping(&clip);
					engine.fill_region_color(&clip, view.view_color());
				}
			}
		}
		engine.unlock_parallel();
	}

	fn index(&self, id: i32) -> Option<usize> {
		self.records.iter().position(|r| r.id == id)
	}

	/// Shows or hides `id`; the region that changed gets cleared.
	fn set_shown(&mut self, id: i32, shown: bool) {
		let Some(i) = self.index(id) else { return };
		if self.records[i].shown == shown {
			return;
		}
		let before = self.records[i].visible.clone();
		self.records[i].shown = shown;
		self.rebuild_clipping();
		let dirty = if shown {
			self.records[i].visible.clone()
		} else {
			before
		};
		self.repaint(&dirty);
	}
}

impl DesktopWindows for Windows {
	fn add_window(&self, window: SharedWindow) {
		let id = lock(&window).id;
		let mut inner = self.lock();
		inner.records.insert(
			0,
			Record {
				id,
				window,
				shown: false,
				visible: Region::new(),
			},
		);
	}

	fn remove_window(&self, id: i32) {
		let mut inner = self.lock();
		inner.set_shown(id, false);
		if let Some(i) = inner.index(id) {
			inner.records.remove(i);
		}
		drop(inner);
		self.dump_if_asked();
	}

	fn show_window(&self, id: i32) {
		self.lock().set_shown(id, true);
		self.dump_if_asked();
	}

	fn hide_window(&self, id: i32) {
		self.lock().set_shown(id, false);
		self.dump_if_asked();
	}

	fn visible_region(&self, id: i32) -> Region {
		let inner = self.lock();
		inner
			.index(id)
			.map(|i| inner.records[i].visible.clone())
			.unwrap_or_default()
	}

	fn draw(&self, id: i32, clipping: &Region, draw: &mut dyn FnMut(&mut DrawingEngine<'_>)) {
		{
			let mut inner = self.lock();
			let Some(i) = inner.index(id) else { return };
			let mut clip = inner.records[i].visible.clone();
			clip.intersect_with(clipping);
			if clip.is_empty() {
				return;
			}
			let Some(fb) = inner.frame_buffer.as_mut() else {
				return;
			};
			let mut engine = fb.engine();
			if !engine.lock_parallel() {
				return;
			}
			engine.constrain_clipping(&clip);
			draw(&mut engine);
			engine.unlock_parallel();
		}
		self.dump_if_asked();
	}

	fn can_draw(&self) -> bool {
		self.lock().frame_buffer.is_some()
	}

	fn draw_background(&self, id: i32, region: &Region) {
		{
			let mut inner = self.lock();
			let Some(i) = inner.index(id) else { return };
			let mut area = inner.records[i].visible.clone();
			area.intersect_with(region);
			let window = inner.records[i].window.clone();
			inner.paint_views(&window, &area);
		}
		self.dump_if_asked();
	}
}

/// The screen size: `VOS_RUST_AS_SCREEN` (`WIDTHxHEIGHT`), 1024x768 by
/// default, until there are real screens.
pub fn screen_size() -> (i32, i32) {
	std::env::var("VOS_RUST_AS_SCREEN")
		.ok()
		.and_then(|s| {
			let (w, h) = s.split_once('x')?;
			Some((w.parse().ok()?, h.parse().ok()?))
		})
		.unwrap_or((1024, 768))
}
