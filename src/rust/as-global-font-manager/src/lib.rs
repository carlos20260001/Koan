//! Bindings to app_server's `GlobalFontManager`
//! (src/servers/app/font/GlobalFontManager.cpp): the system's fonts, as
//! `gFontManager`.
//!
//! app_server starts it before anything draws: a `DrawingEngine`'s Painter
//! begins with its default font. [`start`] does what `AppServer`'s
//! constructor does (create it, make it `gFontManager`, run its looper,
//! which watches and scans the font directories); [`stop`] what its
//! destructor does. Every call goes to app_server's code.

use as_server_font::ServerFont;
use be_status::{check, Error, Result};
use core::ffi::{c_char, c_void, CStr};
use libroot_sys::status_t;
use std::ffi::CString;

extern "C" {
	fn as_global_font_manager_start() -> status_t;
	fn as_global_font_manager_stop();
	fn as_global_font_manager_running() -> bool;
	fn as_global_font_manager_default_font(which: i32) -> *mut c_void;
	fn as_global_font_manager_font(
		family: *const c_char,
		style: *const c_char,
		size: f32,
	) -> *mut c_void;
	fn as_global_font_manager_count_families() -> i32;
	fn as_global_font_manager_family(
		index: i32,
		style_index: i32,
		family: *mut c_char,
		style: *mut c_char,
		size: usize,
	) -> i32;
	fn as_global_font_manager_save_recent_mappings();
}

/// Starts `gFontManager`, unless it runs already.
pub fn start() -> Result<()> {
	check(unsafe { as_global_font_manager_start() })
}

/// Quits `gFontManager`. Fonts taken from it before must be gone.
///
/// Like app_server's own (test-mode) shutdown, this shuts FreeType down
/// while the static `FontCache` still holds faces, which it closes when the
/// process exits: a process that called `stop()` crashes on its way out.
pub fn stop() {
	unsafe { as_global_font_manager_stop() }
}

pub fn is_running() -> bool {
	unsafe { as_global_font_manager_running() }
}

/// One of the default fonts.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Default {
	Plain = 0,
	Bold = 1,
	Fixed = 2,
}

fn running() -> Result<()> {
	if is_running() {
		Ok(())
	} else {
		Err(Error::NO_INIT)
	}
}

/// `DefaultPlainFont()` and the like: a copy of the default font.
pub fn default_font(which: Default) -> Result<ServerFont> {
	running()?;
	let raw = unsafe { as_global_font_manager_default_font(which as i32) };
	if raw.is_null() {
		return Err(Error::NAME_NOT_FOUND);
	}
	// SAFETY: a new copy of the manager's font, allocated for us.
	Ok(unsafe { ServerFont::from_owned_raw(raw) })
}

/// `GetStyle(family, style)` at `size`.
pub fn font(family: &str, style: &str, size: f32) -> Result<ServerFont> {
	running()?;
	let family = CString::new(family).map_err(|_| Error::BAD_VALUE)?;
	let style = CString::new(style).map_err(|_| Error::BAD_VALUE)?;
	let raw = unsafe { as_global_font_manager_font(family.as_ptr(), style.as_ptr(), size) };
	if raw.is_null() {
		return Err(Error::NAME_NOT_FOUND);
	}
	// SAFETY: a new ServerFont the shim allocated for us.
	Ok(unsafe { ServerFont::from_owned_raw(raw) })
}

/// A font family: its name and its styles' names.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Family {
	pub name: String,
	pub styles: Vec<String>,
}

/// Every family and its styles (`CountFamilies()`, `FamilyAt()`), after
/// the directories are scanned.
pub fn families() -> Result<Vec<Family>> {
	running()?;
	let count = unsafe { as_global_font_manager_count_families() };
	let mut out = Vec::new();
	let mut family = [0 as c_char; 256];
	let mut style = [0 as c_char; 256];
	for index in 0..count {
		let styles = unsafe {
			as_global_font_manager_family(index, -1, family.as_mut_ptr(), style.as_mut_ptr(), 256)
		};
		if styles < 0 {
			continue;
		}
		let name = unsafe { CStr::from_ptr(family.as_ptr()) }
			.to_string_lossy()
			.into_owned();
		let mut names = Vec::new();
		for s in 0..styles {
			unsafe {
				as_global_font_manager_family(
					index,
					s,
					family.as_mut_ptr(),
					style.as_mut_ptr(),
					256,
				)
			};
			names.push(
				unsafe { CStr::from_ptr(style.as_ptr()) }
					.to_string_lossy()
					.into_owned(),
			);
		}
		out.push(Family {
			name,
			styles: names,
		});
	}
	Ok(out)
}

/// `SaveRecentFontMappings()`.
pub fn save_recent_mappings() -> Result<()> {
	running()?;
	unsafe { as_global_font_manager_save_recent_mappings() };
	Ok(())
}
