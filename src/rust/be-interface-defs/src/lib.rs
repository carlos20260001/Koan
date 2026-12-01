//! Bindings to libbe's interface defaults (src/kits/interface/InterfaceDefs.cpp):
//! the default UI colors a desktop shares with its applications.

use be_proto::wire::{kColorWhichCount, rgb_color};

extern "C" {
	fn be_default_colors() -> *const rgb_color;
	fn be_color_which_count() -> i32;
}

/// `BPrivate::kDefaultColors`, in `server_read_only_memory`'s order.
pub fn default_colors() -> &'static [rgb_color] {
	let count = unsafe { be_color_which_count() } as usize;
	debug_assert_eq!(count, kColorWhichCount as usize);
	// SAFETY: a static table of libbe's, of that many colors.
	unsafe { core::slice::from_raw_parts(be_default_colors(), count) }
}
