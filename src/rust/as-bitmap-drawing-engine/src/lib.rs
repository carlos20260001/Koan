//! Bindings to app_server's `BitmapDrawingEngine`
//! (src/servers/app/drawing/BitmapDrawingEngine.cpp): a `DrawingEngine`
//! that draws into a bitmap of its own, as app_server does off screen.
//! Every call goes to app_server's code.

use as_drawing_engine::DrawingEngine;
use be_status::{check, Error, Result};
use core::ffi::c_void;
use libroot_sys::status_t;

type Raw = *mut c_void;

extern "C" {
	fn as_bitmap_drawing_engine_new(color_space: i32) -> Raw;
	fn as_bitmap_drawing_engine_delete(e: Raw);
	fn as_bitmap_drawing_engine_engine(e: Raw) -> Raw;
	fn as_bitmap_drawing_engine_set_size(e: Raw, width: i32, height: i32) -> status_t;
	fn as_bitmap_drawing_engine_export(
		e: Raw,
		width: i32,
		height: i32,
		color_space: i32,
		out: *mut u8,
		size: usize,
		bytes_per_row: *mut i32,
	) -> status_t;
}

/// `B_RGB32`: 32 bits a pixel, bytes B, G, R, unused.
pub const B_RGB32: i32 = 0x0008;
/// `B_RGBA32`: 32 bits a pixel, bytes B, G, R, A.
pub const B_RGBA32: i32 = 0x2008;

/// Pixels exported from the engine.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Pixels {
	pub width: i32,
	pub height: i32,
	pub bytes_per_row: usize,
	pub data: Vec<u8>,
}

impl Pixels {
	/// The pixel at (x, y), as its four bytes (B, G, R, A for 32 bits).
	pub fn at(&self, x: i32, y: i32) -> [u8; 4] {
		let at = y as usize * self.bytes_per_row + x as usize * 4;
		self.data[at..at + 4].try_into().unwrap()
	}
}

/// An owned `BitmapDrawingEngine`.
pub struct BitmapDrawingEngine(Raw);

// SAFETY: the engine owns its bitmap and needs no lock (its
// IsExclusiveAccessLocked() is always true); use from one thread at a time.
unsafe impl Send for BitmapDrawingEngine {}

impl BitmapDrawingEngine {
	/// `BitmapDrawingEngine(colorSpace)`, with no bitmap until
	/// [`set_size`](Self::set_size).
	pub fn new(color_space: i32) -> Result<Self> {
		let raw = unsafe { as_bitmap_drawing_engine_new(color_space) };
		if raw.is_null() {
			return Err(Error::NO_MEMORY);
		}
		Ok(BitmapDrawingEngine(raw))
	}

	/// `SetSize()`: a bitmap of at least that size, clipped to its bounds.
	pub fn set_size(&mut self, width: i32, height: i32) -> Result<()> {
		check(unsafe { as_bitmap_drawing_engine_set_size(self.0, width, height) })
	}

	/// The `DrawingEngine` to draw with.
	pub fn engine(&mut self) -> DrawingEngine<'_> {
		// SAFETY: the engine is this object, borrowed for '_.
		unsafe { DrawingEngine::from_raw(as_bitmap_drawing_engine_engine(self.0)) }
	}

	/// `ExportToBitmap()`: a copy of the top-left `width` x `height`
	/// pixels in `color_space` (32-bit spaces).
	pub fn export(&mut self, width: i32, height: i32, color_space: i32) -> Result<Pixels> {
		let bytes_per_row_max = width.max(0) as usize * 4;
		let mut data = vec![0u8; bytes_per_row_max * height.max(0) as usize + 64];
		let mut bytes_per_row = 0;
		check(unsafe {
			as_bitmap_drawing_engine_export(
				self.0,
				width,
				height,
				color_space,
				data.as_mut_ptr(),
				data.len(),
				&mut bytes_per_row,
			)
		})?;
		let bytes_per_row = bytes_per_row as usize;
		data.truncate(bytes_per_row * height as usize);
		Ok(Pixels {
			width,
			height,
			bytes_per_row,
			data,
		})
	}
}

impl Drop for BitmapDrawingEngine {
	fn drop(&mut self) {
		unsafe { as_bitmap_drawing_engine_delete(self.0) }
	}
}
