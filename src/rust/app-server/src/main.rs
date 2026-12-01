//! The app_server binary in Rust (AppServer.cpp's main()).
//!
//!     app_server [signature]
//!
//! With no argument it registers as app_server itself
//! (application/x-vnd.vos-app_server); give another signature to run it
//! beside the C++ one.

use app_server::{AppServer, Hooks, SIGNATURE};
use be_server::Server;

extern "C" {
	#[link_name = "getuid"]
	fn libc_getuid() -> u32;
}

fn main() {
	let signature = std::env::args().nth(1).unwrap_or_else(|| SIGNATURE.into());

	// Create the font server and scan the proper directories.
	if let Err(error) = as_global_font_manager::start() {
		eprintln!("app_server: font manager could not be initialized: {error}");
		std::process::exit(1);
	}

	let server = AppServer::new(unsafe { libc_getuid() });
	let mut server = match Server::new(&signature, Some("picasso"), -1, false, Hooks(server)) {
		Ok(server) => server,
		Err(error) => {
			eprintln!("app_server: cannot register {signature}: {error}");
			std::process::exit(1);
		}
	};
	server.run();
}
