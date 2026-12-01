//! What the binding crates' build scripts share: a `cc::Build` set up the
//! way libbe itself is compiled (compile_commands.json: the include path,
//! `LinuxBuildCompatibility.h`, the flags), and linking libbe.
//!
//! No C++ source corresponds to this crate.

use std::env;
use std::path::{Path, PathBuf};

/// Include directories of libbe's own compile line (compile_commands.json),
/// in its order, without the build tree's and the image's.
pub const INCLUDES: &[&str] = &[
	"headers",
	"headers/build",
	"headers/build/config_headers",
	"headers/config",
	"headers/private",
	"headers/private/hwaccel",
	"headers/private/input",
	"headers/private/shared",
	"headers/private/storage",
	"headers/private/system/arch/x86",
	"headers/private/kernel/arch/x86",
	"headers/libs/agg",
	"headers/libs/linprog",
	"src/kits/tracker",
	"src/system/libroot/os",
	"headers/os",
	"headers/os/account",
	"headers/os/app",
	"headers/os/drivers",
	"headers/os/kernel",
	"headers/os/support",
	"headers/os/storage",
	"headers/os/translation",
	"headers/os/config",
	"headers/os/add-ons/file_system",
	"headers/os/add-ons/graphics",
	"headers/os/add-ons/registrar",
	"headers/os/add-ons/network_settings",
	"headers/os/arch/x86_64",
	"headers/os/device",
	"headers/os/drivers/bus",
	"headers/os/game",
	"headers/os/interface",
	"headers/os/locale",
	"headers/os/location",
	"headers/os/locale/tools",
	"headers/os/mail",
	"headers/os/net",
	"headers/os/telephony",
	"headers/os/posix/compat/sys",
	"headers/os/add-ons/input_server",
	"headers/os/add-ons/tracker",
	"headers/os/media2",
	"headers/os/web",
	"headers/os/midi",
	"headers/os/midi2",
	"headers/os/experimental",
	"headers/os/experimental/package",
	"src/kits",
	"headers/private/app",
	"headers/private/interface",
	"headers/private/kernel",
	"headers/private/print",
	"headers/private/locale",
	"headers/private/libroot",
	"headers/private/system",
	"src/kits/accounts/libaccounts",
	"src/kits/telephony/libtelephony",
	"src/kits/bluetooth/libbluetooth",
	"headers/private/bluetooth",
	"headers/private/device",
	"src/kits/interface/.",
	"src/kits/interface/layouter",
	"src/kits/interface/textview_support",
	"headers/private/tracker",
	"headers/private/media",
	"src/kits/location",
	"src/kits/location/private",
	"src/kits/network/libnetapi",
	"headers/private/net",
	"headers/private/netservices",
	"src/kits/storage/.",
	"src/kits/storage/mime",
	"src/kits/storage/disk_device",
	"src/kits/storage/disk_device/jobs",
	"headers/private/support",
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
	cxx_with(INCLUDES)
}

/// A C++ build with libbe's flags and the given include path, in order
/// (for app_server, whose own headers must come where its build puts them).
pub fn cxx_with(includes: &[&str]) -> cc::Build {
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
	for dir in includes {
		build.include(root.join(dir));
	}
	build
}

/// The include path app_server is built with, in its order
/// (compile_commands.json), and AGG's FreeType adapter.
pub const APP_SERVER_INCLUDES: &[&str] = &[
	"headers",
	"headers/build",
	"headers/build/config_headers",
	"headers/config",
	"headers/private",
	"headers/private/hwaccel",
	"headers/private/input",
	"headers/private/shared",
	"headers/private/storage",
	"headers/private/system/arch/x86",
	"headers/private/kernel/arch/x86",
	"headers/libs/agg",
	"headers/libs/linprog",
	"src/kits/tracker",
	"src/system/libroot/os",
	"headers/os",
	"headers/os/account",
	"headers/os/app",
	"headers/os/drivers",
	"headers/os/kernel",
	"headers/os/support",
	"headers/os/storage",
	"headers/os/translation",
	"headers/os/config",
	"headers/os/add-ons/file_system",
	"headers/os/add-ons/graphics",
	"headers/os/add-ons/registrar",
	"headers/os/add-ons/network_settings",
	"headers/os/arch/x86_64",
	"headers/os/device",
	"headers/os/drivers/bus",
	"headers/os/game",
	"headers/os/interface",
	"headers/os/locale",
	"headers/os/location",
	"headers/os/locale/tools",
	"headers/os/mail",
	"headers/os/net",
	"headers/os/telephony",
	"headers/os/posix/compat/sys",
	"headers/os/add-ons/input_server",
	"headers/os/add-ons/tracker",
	"headers/os/media2",
	"headers/os/web",
	"headers/os/midi",
	"headers/os/midi2",
	"headers/os/experimental",
	"headers/os/experimental/package",
	"src/libs/backlight",
	"src/servers/app/drawing",
	"src/servers/app/drawing/interface/linux",
	"src/servers/app/drawing/interface/linux/drm",
	"src/servers/app/drawing/interface/linux/fbdev",
	"src/servers/app/drawing/interface/local",
	"src/servers/app/drawing/interface/remote",
	"src/servers/app/font",
	"src/servers/app/stackandtile",
	"src/servers/app/decorator",
	"src/servers/app/drawing/Painter",
	"src/servers/app/drawing/Painter/drawing_modes",
	"src/servers/app/drawing/interface/linux/kms",
	"headers/private/graphics/common",
	"src/servers/app",
	"headers/private/app",
	"headers/private/interface",
	"headers/private/graphics",
	"headers/private/kernel",
	"headers/private/support",
	"headers/private/system",
	"src/libs/agg/font_freetype",
];

/// app_server's -iquote directories: its quoted includes look here first.
pub const APP_SERVER_QUOTE_INCLUDES: &[&str] = &[
	"src/servers/app",
	"src/servers/app/drawing/Painter/bitmap_painter",
	"src/add-ons/input_server/devices/keyboard",
];

/// A C++ build set up the way app_server is compiled: its include path in
/// its order, its -iquote directories, FreeType's headers
/// (`VOS_FREETYPE_INCLUDE`, by default the build host's).
pub fn app_server_cxx() -> cc::Build {
	let root = tree_root();
	let mut build = cxx_with(APP_SERVER_INCLUDES);
	println!("cargo:rerun-if-env-changed=VOS_FREETYPE_INCLUDE");
	let freetype =
		env::var("VOS_FREETYPE_INCLUDE").unwrap_or_else(|_| "/usr/include/freetype2".into());
	build.include(freetype);
	for dir in APP_SERVER_QUOTE_INCLUDES {
		build.flag(format!("-iquote{}", root.join(dir).display()));
	}
	build
}

/// Compiles an app_server binding crate's shim, like [`shim`] but with
/// app_server's compile setup. The app_server code it calls comes from
/// as-cxx.
pub fn app_server_shim(name: &str, files: &[&str]) {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let mut build = app_server_cxx();
	for file in files {
		println!("cargo:rerun-if-changed={file}");
		build.file(manifest.join(file));
	}
	build.compile(name);
	link_libbe();
}

fn link_libbe() {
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
