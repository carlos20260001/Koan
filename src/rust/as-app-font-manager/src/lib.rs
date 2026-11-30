//! Bindings to app_server's `AppFontManager`
//! (src/servers/app/font/AppFontManager.cpp): fonts loaded from a file or
//! from memory, as an application adds its own. Every call goes to
//! app_server's code.

use as_cxx as _;
use be_status::{check, Error, Result};
use core::ffi::{c_char, c_void};
use libroot_sys::status_t;
use std::ffi::CString;

type Raw = *mut c_void;

extern "C" {
	fn as_font_init_freetype() -> status_t;
	fn as_app_font_manager_new() -> Raw;
	fn as_app_font_manager_delete(m: Raw);
	fn as_app_font_manager_add_file(
		m: Raw,
		path: *const c_char,
		index: u16,
		instance: u16,
		family: *mut u16,
		style: *mut u16,
	) -> status_t;
	fn as_app_font_manager_add_memory(
		m: Raw,
		data: *const u8,
		size: usize,
		index: u16,
		instance: u16,
		family: *mut u16,
		style: *mut u16,
	) -> status_t;
	fn as_app_font_manager_style(m: Raw, family: u16, style: u16) -> Raw;
}

/// A font's family and style ids in its manager.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FontId {
	pub family: u16,
	pub style: u16,
}

/// An owned `AppFontManager`.
pub struct AppFontManager(Raw);

// SAFETY: the manager locks itself around every call.
unsafe impl Send for AppFontManager {}
unsafe impl Sync for AppFontManager {}

impl AppFontManager {
	/// A manager with no fonts. Sets up FreeType first, as app_server's
	/// startup does.
	pub fn new() -> Result<Self> {
		check(unsafe { as_font_init_freetype() })?;
		let raw = unsafe { as_app_font_manager_new() };
		if raw.is_null() {
			return Err(Error::NO_MEMORY);
		}
		Ok(AppFontManager(raw))
	}

	/// `AddUserFontFromFile()`: face `index` (and variation `instance`) of
	/// the font file at `path`.
	pub fn add_file(&self, path: &str, index: u16, instance: u16) -> Result<FontId> {
		let path = CString::new(path).map_err(|_| Error::BAD_VALUE)?;
		let (mut family, mut style) = (0, 0);
		check(unsafe {
			as_app_font_manager_add_file(
				self.0,
				path.as_ptr(),
				index,
				instance,
				&mut family,
				&mut style,
			)
		})?;
		Ok(FontId { family, style })
	}

	/// `AddUserFontFromMemory()`. The manager keeps reading `data` while
	/// the font is in use, so it is leaked for the life of the process.
	pub fn add_memory(&self, data: Vec<u8>, index: u16, instance: u16) -> Result<FontId> {
		let data: &'static [u8] = Vec::leak(data);
		let (mut family, mut style) = (0, 0);
		check(unsafe {
			as_app_font_manager_add_memory(
				self.0,
				data.as_ptr(),
				data.len(),
				index,
				instance,
				&mut family,
				&mut style,
			)
		})?;
		Ok(FontId { family, style })
	}

	/// The `FontStyle*` for `id`, for as-server-font.
	pub fn style_raw(&self, id: FontId) -> Option<*mut c_void> {
		let raw = unsafe { as_app_font_manager_style(self.0, id.family, id.style) };
		(!raw.is_null()).then_some(raw)
	}
}

impl Drop for AppFontManager {
	fn drop(&mut self) {
		unsafe { as_app_font_manager_delete(self.0) }
	}
}
