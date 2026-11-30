//! Builds libbe's LinkSender.cpp, LinkReceiver.cpp and Message.cpp, with
//! the sources they need (BRegion, BShape, BGradient, BMemoryIO, ...), over the fake kernel in
//! harness/harness.cpp. Nothing here links libbe or libroot: the tests run
//! on the build host.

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
];

/// Include directories of libbe's own compile line (compile_commands.json)
/// that these sources reach.
const INCLUDES: &[&str] = &[
	"headers",
	"headers/build",
	"headers/build/config_headers",
	"headers/config",
	"headers/private",
	"headers/private/app",
	"headers/private/interface",
	"headers/private/kernel",
	"headers/private/libroot",
	"headers/private/shared",
	"headers/private/support",
	"headers/private/system",
	"headers/private/system/arch/x86",
	"headers/private/storage",
	"headers/os",
	"headers/os/app",
	"headers/os/interface",
	"headers/os/kernel",
	"headers/os/locale",
	"headers/os/storage",
	"headers/os/support",
	"src/kits",
	"src/kits/app",
	"src/kits/interface",
];

fn main() {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let root = manifest.join("../../..").canonicalize().unwrap();

	let mut build = cc::Build::new();
	build
		.cpp(true)
		.std("c++17")
		.define("__VOS__", "1")
		.flag(format!(
			"-include{}",
			root.join("headers/build/LinuxBuildCompatibility.h")
				.display()
		))
		.flag("-fpermissive")
		.flag("-fexceptions")
		.flag_if_supported("-Wno-multichar")
		.flag_if_supported("-Wno-deprecated")
		.warnings(false)
		// The tests, not this crate, call into the harness: keep all of it.
		.link_lib_modifier("+whole-archive");
	for dir in INCLUDES {
		build.include(root.join(dir));
	}
	for source in SOURCES {
		let path = root.join(source);
		println!("cargo:rerun-if-changed={}", path.display());
		build.file(path);
	}
	for file in [
		"harness/harness.cpp",
		"harness/stubs.cpp",
		"harness/message.cpp",
	] {
		println!("cargo:rerun-if-changed={file}");
		build.file(manifest.join(file));
	}
	build.compile("be_link_compat_cpp");
	println!("cargo:rustc-link-lib=dylib=stdc++");
}
