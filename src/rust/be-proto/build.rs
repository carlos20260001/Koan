//! Generates the app_server protocol from the headers libbe is built with:
//! the AS_* opcodes of ServerProtocol.h (their order is the wire format), the
//! structs of ServerProtocolStructs.h and the link framing of link_message.h.

use std::cell::RefCell;
use std::env;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use bindgen::callbacks::{EnumVariantValue, ParseCallbacks};

#[derive(Debug, Default)]
struct Opcodes(Rc<RefCell<Vec<(String, i64)>>>);

impl ParseCallbacks for Opcodes {
	fn enum_variant_name(
		&self,
		_enum_name: Option<&str>,
		name: &str,
		value: EnumVariantValue,
	) -> Option<String> {
		if name.starts_with("AS_") {
			let value = match value {
				EnumVariantValue::Signed(v) => v,
				EnumVariantValue::Unsigned(v) => v as i64,
				EnumVariantValue::Boolean(v) => v as i64,
			};
			let mut list = self.0.borrow_mut();
			if !list.iter().any(|(n, _)| n == name) {
				list.push((name.to_string(), value));
			}
		}
		None
	}
}

fn main() {
	let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
	let root = manifest.join("../../..").canonicalize().unwrap();
	let headers = root.join("headers");
	let app_kit = root.join("src/kits/app");
	let out = PathBuf::from(env::var("OUT_DIR").unwrap());

	for file in [
		manifest.join("wrapper.hpp"),
		headers.join("private/app/ServerProtocol.h"),
		headers.join("private/app/ServerProtocolStructs.h"),
		app_kit.join("link_message.h"),
		headers.join("private/app/ServerReadOnlyMemory.h"),
	] {
		println!("cargo:rerun-if-changed={}", file.display());
	}

	let opcodes = Rc::new(RefCell::new(Vec::new()));
	let bindings = bindgen::Builder::default()
		.header(manifest.join("wrapper.hpp").to_str().unwrap())
		.clang_args(clang_args(&headers, &app_kit))
		.parse_callbacks(Box::new(Opcodes(opcodes.clone())))
		.allowlist_type("View.*Info")
		.allowlist_type("message_header")
		.allowlist_type("clipping_rect|BPoint|BRect|rgb_color|pattern")
		.allowlist_type("server_read_only_memory|color_map")
		.allowlist_var("kColorWhich(Count|LastContinuous)")
		.allowlist_type("BGradient_(Type|ColorStop)")
		.allowlist_var("BGradient_Type_.*")
		.allowlist_var("k(LinkCode|InitialBufferSize|MaxBufferSize|NeedsReply)")
		.allowlist_var("kFrameLines.*")
		.allowlist_var("AS_PROTOCOL_VERSION|AS_REQUEST_COLOR_KEY")
		.allowlist_var("k(Allocator|Framebuffer|Heap)")
		.allowlist_var("B_[A-Z0-9_]+_TYPE")
		.opaque_type("BAffineTransform")
		.use_core()
		.derive_default(true)
		.derive_debug(true)
		.derive_copy(true)
		.derive_partialeq(true)
		.layout_tests(true)
		.generate()
		.expect("bindgen failed on the app_server protocol headers");
	bindings.write_to_file(out.join("protocol.rs")).unwrap();

	write_opcodes(&opcodes.borrow(), &out.join("opcodes.rs"));
}

fn write_opcodes(list: &[(String, i64)], path: &Path) {
	assert!(
		list.iter().any(|(n, _)| n == "AS_LAST_CODE"),
		"AS_* opcodes not found in ServerProtocol.h"
	);
	let mut s = String::new();
	s.push_str("// Generated from headers/private/app/ServerProtocol.h.\n\n");
	for (name, value) in list {
		writeln!(s, "pub const {name}: i32 = {value};").unwrap();
	}
	s.push_str("\n/// Name of an opcode, the way `code_to_name` prints it.\n");
	s.push_str("pub fn opcode_name(code: i32) -> Option<&'static str> {\n\tmatch code {\n");
	let mut seen = std::collections::HashSet::new();
	for (name, value) in list {
		// AS_GET_DESKTOP and AS_REGISTER_INPUT_SERVER... aliases share a
		// value only if the header says so; the first name wins.
		if seen.insert(*value) {
			writeln!(s, "\t\t{value} => Some(\"{name}\"),").unwrap();
		}
	}
	s.push_str("\t\t_ => None,\n\t}\n}\n\n");
	writeln!(s, "/// Every opcode, in header order.").unwrap();
	writeln!(s, "pub const OPCODES: [(&str, i32); {}] = [", list.len()).unwrap();
	for (name, value) in list {
		writeln!(s, "\t(\"{name}\", {value}),").unwrap();
	}
	s.push_str("];\n");
	std::fs::write(path, s).unwrap();
}

/// The C++ flags libbe is compiled with (compile_commands.json), trimmed to
/// what these headers reach.
fn clang_args(headers: &Path, app_kit: &Path) -> Vec<String> {
	let mut args = vec![
		"-x".into(),
		"c++".into(),
		"-std=c++17".into(),
		"-D__VOS__=1".into(),
		format!(
			"-include{}",
			headers.join("build/LinuxBuildCompatibility.h").display()
		),
		format!("-I{}", app_kit.display()),
	];
	for dir in [
		"",
		"build",
		"build/config_headers",
		"config",
		"private",
		"private/app",
		"private/interface",
		"private/shared",
		"os/support",
		"os/storage",
		"private/system",
		"os",
		"os/app",
		"os/interface",
		"os/kernel",
		"os/support",
		"os/storage",
		"os/locale",
	] {
		args.push(format!("-I{}", headers.join(dir).display()));
	}
	args
}
