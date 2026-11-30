//! Compiles app_server's drawing and font code and AGG, as src/servers/app
//! and src/libs/agg build them, and what they take from libshared, into a
//! static library. The as-* binding crates
//! link it; the linker keeps only what their calls reach. libbe and libroot
//! come from the libraries (on a target) or be-host (on the build host);
//! FreeType from the system.
//!

use std::path::{Path, PathBuf};

/// app_server's drawing and font layers (sources as its CMakeLists.txt
/// builds them, relative to src/servers/app): what the Rust server reuses.
/// Windows, views, desktops, applications and their messaging (ServerApp,
/// ServerWindow, Desktop, Window, View, Canvas, ServerPicture, ...) are
/// what it reimplements, and stay out; so does what only they use.
const SOURCES: &[&str] = &[
	"Angle.cpp",
	"ClientMemoryAllocator.cpp",
	"CursorData.cpp",
	"DrawState.cpp",
	"IntPoint.cpp",
	"IntRect.cpp",
	"MultiLocker.cpp",
	"RGBColor.cpp",
	"ServerBitmap.cpp",
	"ServerCursor.cpp",
	"ServerFont.cpp",
	"SystemPalette.cpp",
	"drawing/AlphaMask.cpp",
	"drawing/AlphaMaskCache.cpp",
	"drawing/BBitmapBuffer.cpp",
	"drawing/BitmapBuffer.cpp",
	"drawing/BitmapDrawingEngine.cpp",
	"drawing/BitmapHWInterface.cpp",
	"drawing/DrawingEngine.cpp",
	"drawing/HWInterface.cpp",
	"drawing/MallocBuffer.cpp",
	"drawing/Overlay.cpp",
	"drawing/PatternHandler.cpp",
	"drawing/ScaledReadback.cpp",
	"drawing/drawing_support.cpp",
	"drawing/Painter/AGGTextRenderer.cpp",
	"drawing/Painter/GlobalSubpixelSettings.cpp",
	"drawing/Painter/Painter.cpp",
	"drawing/Painter/Transformable.cpp",
	"drawing/Painter/bitmap_painter/BitmapPainter.cpp",
	"drawing/Painter/drawing_modes/PixelFormat.cpp",
	"font/AppFontManager.cpp",
	"font/ColorGlyphRenderer.cpp",
	"font/FontCache.cpp",
	"font/FontCacheEntry.cpp",
	"font/FontEngine.cpp",
	"font/FontFamily.cpp",
	"font/FontManager.cpp",
	"font/FontStyle.cpp",
	"font/GlobalFontManager.cpp",
	"font/OpenTypeLigatures.cpp",
];

/// The libshared sources app_server's drawing and fonts reach.
const LIBSHARED: &[&str] = &["BRWLocker.cpp", "EmojiTables.cpp", "HashString.cpp"];

fn agg_sources(dir: &Path) -> Vec<PathBuf> {
	let mut out: Vec<PathBuf> = std::fs::read_dir(dir)
		.unwrap()
		.filter_map(|e| e.ok().map(|e| e.path()))
		.filter(|p| p.extension().is_some_and(|e| e == "cpp"))
		.collect();
	out.sort();
	out
}

fn main() {
	let root = be_build::tree_root();
	let mut build = be_build::app_server_cxx();

	let app = root.join("src/servers/app");
	for file in SOURCES {
		build.file(app.join(file));
	}
	let agg = root.join("src/libs/agg");
	for file in agg_sources(&agg.join("src")) {
		build.file(file);
	}
	build.file(agg.join("font_freetype/agg_font_freetype.cpp"));
	// What app_server takes from libshared (src/kits/shared), which it
	// links statically.
	for file in LIBSHARED {
		build.file(root.join("src/kits/shared").join(file));
	}
	println!("cargo:rerun-if-changed={}", app.display());
	println!("cargo:rerun-if-changed={}", agg.display());

	build.compile("as_cxx");
	println!("cargo:rustc-link-lib=dylib=freetype");
	println!("cargo:rustc-link-lib=dylib=stdc++");
}
