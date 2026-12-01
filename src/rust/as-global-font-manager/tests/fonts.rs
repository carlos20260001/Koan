//! as-global-font-manager: gFontManager, app_server's system font manager.
//!
//! Target only: GlobalFontManager is a BLooper (threads, a message loop)
//! that finds and watches the font directories through the storage kit and
//! node monitoring, which the build host's stand-in (be-host) does not
//! provide. Built with the `link` feature, against the real libbe and
//! libroot:
//!
//!     cargo test -p as-global-font-manager --features link

#![cfg(feature = "link")]

#[test]
fn starts_and_lists_fonts() {
	as_global_font_manager::start().unwrap();
	let plain =
		as_global_font_manager::default_font(as_global_font_manager::Default::Plain).unwrap();
	assert!(plain.size() > 0.0);
	let families = as_global_font_manager::families().unwrap();
	assert!(!families.is_empty());
	let first = &families[0];
	let font = as_global_font_manager::font(&first.name, &first.styles[0], 14.0).unwrap();
	assert_eq!(font.family(), first.name);
	assert!(font.string_width("Hello") > 0.0);
	// No stop(): quitting gFontManager shuts FreeType down, and the static
	// FontCache's entries still hold faces they close when the process
	// exits (app_server's own test-mode shutdown does the same).
}
