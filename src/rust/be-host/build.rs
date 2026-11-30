//! Builds libbe's LinkSender.cpp, LinkReceiver.cpp, Message.cpp,
//! Messenger.cpp and the
//! sources they need (BRegion, BShape, BGradient, BMemoryIO, ...) over the
//! fake kernel in harness/harness.cpp, so the binding crates can be tested
//! on the build host: there, these sources take the place of libbe.so.

use std::env;
use std::path::PathBuf;

/// libbe sources compiled as they are.
const SOURCES: &[&str] = &[
	"src/kits/app/LinkSender.cpp",
	"src/kits/app/LinkReceiver.cpp",
	"src/kits/interface/Region.cpp",
	"src/kits/interface/RegionSupport.cpp",
	"src/kits/interface/Rect.cpp",
	"src/kits/interface/Point.cpp",
	"src/kits/interface/Shape.cpp",
	"src/kits/interface/Gradient.cpp",
	"src/kits/interface/GradientLinear.cpp",
	"src/kits/interface/GradientRadial.cpp",
	"src/kits/interface/GradientRadialFocus.cpp",
	"src/kits/interface/GradientDiamond.cpp",
	"src/kits/interface/GradientConic.cpp",
	"src/kits/support/List.cpp",
	"src/kits/support/String.cpp",
	"src/kits/support/Referenceable.cpp",
	"src/kits/app/Message.cpp",
	"src/kits/support/DataIO.cpp",
	"src/kits/support/BlockCache.cpp",
	"src/kits/interface/AffineTransform.cpp",
	"src/kits/support/Flattenable.cpp",
	"src/kits/app/Messenger.cpp",
];

fn main() {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let root = be_build::tree_root();
	let mut build = be_build::cxx();
	// The tests, not this crate, call into it: keep all of it.
	build.link_lib_modifier("+whole-archive");
	for source in SOURCES {
		let path = root.join(source);
		println!("cargo:rerun-if-changed={}", path.display());
		build.file(path);
	}
	for file in [
		"harness/harness.cpp",
		"harness/stubs.cpp",
		"harness/message.cpp",
		"harness/app_stubs.cpp",
		"harness/globals.cpp",
	] {
		println!("cargo:rerun-if-changed={file}");
		build.file(manifest.join(file));
	}
	build.compile("be_host_cpp");
	println!("cargo:rustc-link-lib=dylib=stdc++");
}
