//! Bindings to app_server's system palette (src/servers/app/SystemPalette.cpp):
//! the 8-bit color map behind `B_CMAP8`, which every desktop puts in the
//! memory it shares with its applications.

use as_cxx as _;
use be_proto::wire::color_map;
use std::sync::Once;

extern "C" {
	fn as_initialize_color_map();
	fn as_system_color_map() -> *const color_map;
}

/// `InitializeColorMap()` (once) and `SystemColorMap()`.
pub fn system_color_map() -> &'static color_map {
	static INIT: Once = Once::new();
	INIT.call_once(|| unsafe { as_initialize_color_map() });
	// SAFETY: a static of app_server's, initialized above and never freed.
	unsafe { &*as_system_color_map() }
}
