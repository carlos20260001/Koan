//! Bindings to app_server's `ServerFont` (src/servers/app/ServerFont.cpp):
//! a font at a size, as app_server measures and draws with it. Every call
//! goes to app_server's code (FreeType underneath).

use as_app_font_manager::{AppFontManager, FontId};
use be_status::{check, Error, Result};
use be_wire::{BPoint, BRect};
use core::ffi::{c_char, c_void, CStr};
use libroot_sys::status_t;
use std::any::Any;
use std::sync::Arc;

type Raw = *mut c_void;

/// `font_height`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct FontHeight {
	pub ascent: f32,
	pub descent: f32,
	pub leading: f32,
}

extern "C" {
	fn as_server_font_new(style: Raw, size: f32) -> Raw;
	fn as_server_font_clone(other: Raw) -> Raw;
	fn as_server_font_delete(f: Raw);
	fn as_server_font_size(f: Raw) -> f32;
	fn as_server_font_set_size(f: Raw, size: f32);
	fn as_server_font_rotation(f: Raw) -> f32;
	fn as_server_font_set_rotation(f: Raw, value: f32);
	fn as_server_font_shear(f: Raw) -> f32;
	fn as_server_font_set_shear(f: Raw, value: f32);
	fn as_server_font_flags(f: Raw) -> u32;
	fn as_server_font_set_flags(f: Raw, value: u32);
	fn as_server_font_face(f: Raw) -> u16;
	fn as_server_font_set_face(f: Raw, face: u16) -> status_t;
	fn as_server_font_family(f: Raw) -> *const c_char;
	fn as_server_font_style(f: Raw) -> *const c_char;
	fn as_server_font_string_width(f: Raw, string: *const c_char, length: i32) -> f32;
	fn as_server_font_height(f: Raw, height: *mut FontHeight);
	fn as_server_font_bounding_box(f: Raw, out: *mut BRect);
	fn as_server_font_escapements(
		f: Raw,
		string: *const c_char,
		length: i32,
		count: i32,
		out: *mut BPoint,
	) -> status_t;
}

/// What a font's style belongs to, kept alive as long as the font.
type Keep = Option<Arc<dyn Any + Send + Sync>>;

/// An owned `ServerFont`. It keeps its font manager alive.
pub struct ServerFont {
	raw: Raw,
	keep: Keep,
}

// SAFETY: a ServerFont is a style reference and settings; its style locks
// itself where FreeType needs it.
unsafe impl Send for ServerFont {}

impl ServerFont {
	/// `ServerFont(style, size)` for the font `id` of `manager`.
	pub fn new(manager: &Arc<AppFontManager>, id: FontId, size: f32) -> Result<Self> {
		let style = manager.style_raw(id).ok_or(Error::NAME_NOT_FOUND)?;
		// SAFETY: the style belongs to the manager, kept alive with the font.
		unsafe { Self::from_style_raw(style, size, Some(manager.clone())) }
	}

	/// `ServerFont(style, size)` for a `FontStyle*` from a font manager.
	///
	/// # Safety
	/// `style` is a valid `FontStyle*` of a manager that `keep` keeps alive
	/// (or that lives for the rest of the process, with `None`).
	pub unsafe fn from_style_raw(style: *mut c_void, size: f32, keep: Keep) -> Result<Self> {
		let raw = unsafe { as_server_font_new(style, size) };
		if raw.is_null() {
			return Err(Error::NO_MEMORY);
		}
		Ok(ServerFont { raw, keep })
	}

	/// Takes ownership of a new `ServerFont*` from a font manager that
	/// lives for the rest of the process (the global one).
	///
	/// # Safety
	/// `raw` is a valid `ServerFont*` nobody else deletes.
	pub unsafe fn from_owned_raw(raw: *mut c_void) -> Self {
		assert!(!raw.is_null());
		ServerFont { raw, keep: None }
	}

	/// A copy of a `ServerFont` app_server owns.
	///
	/// # Safety
	/// `font` is a valid `ServerFont*` whose manager lives for the rest of
	/// the process (the global font manager's fonts).
	pub unsafe fn copy_of_raw(font: *mut c_void) -> Self {
		let raw = unsafe { as_server_font_clone(font) };
		assert!(!raw.is_null(), "out of memory");
		ServerFont { raw, keep: None }
	}

	/// The `ServerFont*` for passing to other app_server bindings.
	pub fn as_raw(&self) -> *mut c_void {
		self.raw
	}

	pub fn size(&self) -> f32 {
		unsafe { as_server_font_size(self.raw) }
	}

	pub fn set_size(&mut self, size: f32) {
		unsafe { as_server_font_set_size(self.raw, size) }
	}

	pub fn rotation(&self) -> f32 {
		unsafe { as_server_font_rotation(self.raw) }
	}

	pub fn set_rotation(&mut self, value: f32) {
		unsafe { as_server_font_set_rotation(self.raw, value) }
	}

	pub fn shear(&self) -> f32 {
		unsafe { as_server_font_shear(self.raw) }
	}

	pub fn set_shear(&mut self, value: f32) {
		unsafe { as_server_font_set_shear(self.raw, value) }
	}

	pub fn flags(&self) -> u32 {
		unsafe { as_server_font_flags(self.raw) }
	}

	pub fn set_flags(&mut self, value: u32) {
		unsafe { as_server_font_set_flags(self.raw, value) }
	}

	pub fn face(&self) -> u16 {
		unsafe { as_server_font_face(self.raw) }
	}

	/// `SetFace()`: a style of the same family with that face.
	pub fn set_face(&mut self, face: u16) -> Result<()> {
		check(unsafe { as_server_font_set_face(self.raw, face) })
	}

	pub fn family(&self) -> String {
		unsafe { CStr::from_ptr(as_server_font_family(self.raw)) }
			.to_string_lossy()
			.into_owned()
	}

	pub fn style(&self) -> String {
		unsafe { CStr::from_ptr(as_server_font_style(self.raw)) }
			.to_string_lossy()
			.into_owned()
	}

	/// `StringWidth()` of UTF-8 `text`.
	pub fn string_width(&self, text: &str) -> f32 {
		unsafe { as_server_font_string_width(self.raw, text.as_ptr().cast(), text.len() as i32) }
	}

	/// `GetHeight()`.
	pub fn height(&self) -> FontHeight {
		let mut height = FontHeight::default();
		unsafe { as_server_font_height(self.raw, &mut height) };
		height
	}

	/// `BoundingBox()`.
	pub fn bounding_box(&self) -> BRect {
		let mut out = BRect::default();
		unsafe { as_server_font_bounding_box(self.raw, &mut out) };
		out
	}

	/// `GetEscapements()`: each character's advance, in em units.
	pub fn escapements(&self, text: &str) -> Result<Vec<BPoint>> {
		let count = text.chars().count();
		let mut out = vec![BPoint::default(); count];
		check(unsafe {
			as_server_font_escapements(
				self.raw,
				text.as_ptr().cast(),
				text.len() as i32,
				count as i32,
				out.as_mut_ptr(),
			)
		})?;
		Ok(out)
	}
}

impl Clone for ServerFont {
	fn clone(&self) -> Self {
		let raw = unsafe { as_server_font_clone(self.raw) };
		assert!(!raw.is_null(), "out of memory");
		ServerFont {
			raw,
			keep: self.keep.clone(),
		}
	}
}

impl core::fmt::Debug for ServerFont {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		f.debug_struct("ServerFont")
			.field("family", &self.family())
			.field("style", &self.style())
			.field("size", &self.size())
			.finish()
	}
}

impl Drop for ServerFont {
	fn drop(&mut self) {
		unsafe { as_server_font_delete(self.raw) }
	}
}
