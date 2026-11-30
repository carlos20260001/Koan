//! What the binding crates' build scripts share: a `cc::Build` set up the
//! way libbe itself is compiled (compile_commands.json: the include path,
//! `LinuxBuildCompatibility.h`, the flags), and linking libbe.
//!
//! No C++ source corresponds to this crate.

use std::env;
use std::path::{Path, PathBuf};

/// Include directories of libbe's own compile line that the shims and the
/// libbe sources compiled for host tests reach.
pub const INCLUDES: &[&str] = &[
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
	"headers/private/storage",
	"headers/private/support",
	"headers/private/system",
	"headers/private/system/arch/x86",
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

/// The root of the source tree (three levels above a crate in src/rust).
pub fn tree_root() -> PathBuf {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let mut dir: &Path = &manifest;
	while !dir.join("headers/os/kernel/OS.h").exists() {
		dir = dir.parent().expect("not inside the source tree");
	}
	dir.to_path_buf()
}

/// A C++ build with libbe's flags and include path.
pub fn cxx() -> cc::Build {
	let root = tree_root();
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
		.warnings(false);
	for dir in INCLUDES {
		build.include(root.join(dir));
	}
	build
}

/// Compiles a crate's shim (files relative to its manifest directory) into
/// a static library named `name`, and links libbe when the crate's `link`
/// feature is on. Without it the shim's references to libbe stay open, to
/// be resolved by whatever the final binary links (libbe.so on a target,
/// be-host's libbe sources on the build host).
pub fn shim(name: &str, files: &[&str]) {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let mut build = cxx();
	for file in files {
		println!("cargo:rerun-if-changed={file}");
		build.file(manifest.join(file));
	}
	build.compile(name);

	println!("cargo:rerun-if-env-changed=VOS_LIBBE_DIR");
	if env::var_os("CARGO_FEATURE_LINK").is_some() {
		if let Some(dir) = env::var_os("VOS_LIBBE_DIR") {
			println!(
				"cargo:rustc-link-search=native={}",
				PathBuf::from(dir).display()
			);
		}
		println!("cargo:rustc-link-lib=dylib=be");
	}
	println!("cargo:rustc-link-lib=dylib=stdc++");
}
