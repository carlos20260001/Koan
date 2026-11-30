//! Generates bindings to <OS.h> from the tree's own headers, so they follow
//! every change to the kernel API without a checked-in copy to go stale.

use std::env;
use std::path::PathBuf;

fn main() {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let root = manifest.join("../../..").canonicalize().unwrap();
	let headers = root.join("headers");

	println!("cargo:rerun-if-changed=wrapper.h");
	println!(
		"cargo:rerun-if-changed={}",
		headers.join("os/kernel/OS.h").display()
	);
	println!(
		"cargo:rerun-if-changed={}",
		headers.join("os/support/SupportDefs.h").display()
	);
	println!(
		"cargo:rerun-if-changed={}",
		headers.join("os/support/Errors.h").display()
	);
	println!("cargo:rerun-if-env-changed=VOS_LIBROOT_DIR");

	if env::var_os("CARGO_FEATURE_LINK").is_some() {
		if let Some(dir) = env::var_os("VOS_LIBROOT_DIR") {
			println!(
				"cargo:rustc-link-search=native={}",
				PathBuf::from(dir).display()
			);
		}
		println!("cargo:rustc-link-lib=dylib=root");
	}
	println!("cargo:include={}", headers.display());

	let bindings = bindgen::Builder::default()
		.header(manifest.join("wrapper.h").to_str().unwrap())
		.clang_args(clang_args(&headers))
		.allowlist_file(".*/headers/os/kernel/OS\\.h")
		.allowlist_file(".*/headers/os/support/SupportDefs\\.h")
		.allowlist_file(".*/headers/os/support/Errors\\.h")
		.allowlist_file(".*/headers/config/types\\.h")
		.default_macro_constant_type(bindgen::MacroTypeVariation::Signed)
		.use_core()
		.derive_default(true)
		.layout_tests(true)
		.generate()
		.expect("bindgen failed on <OS.h>");

	let out = PathBuf::from(env::var("OUT_DIR").unwrap());
	bindings.write_to_file(out.join("os.rs")).unwrap();
}

/// The include path the C++ build gives libbe (see compile_commands.json),
/// trimmed to what <OS.h> reaches.
pub fn clang_args(headers: &std::path::Path) -> Vec<String> {
	let mut args = vec![
		"-x".into(),
		"c".into(),
		"-D__VOS__=1".into(),
		format!(
			"-include{}",
			headers.join("build/LinuxBuildCompatibility.h").display()
		),
	];
	for dir in [
		"",
		"build",
		"config",
		"os",
		"os/kernel",
		"os/support",
		"os/storage",
		"os/app",
		"os/interface",
		"private",
		"private/system",
	] {
		args.push(format!("-I{}", headers.join(dir).display()));
	}
	args
}
