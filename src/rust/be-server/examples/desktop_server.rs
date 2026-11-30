//! A server that answers `AS_GET_DESKTOP` the way app_server's
//! `AppServer::MessageReceived()` does, with a port standing in for the
//! desktop. For trying the bindings on a target (needs the `link` feature):
//!
//!     desktop_server [signature]
//!
//! The default signature is a test one, so it can run beside the real
//! app_server; pass `application/x-vnd.vos-app_server` to stand in for it.

use be_message::Message;
use be_server::{Hooks, Running, Server};
use std::ffi::CString;

struct Desktops {
	/// The port answered for every desktop request.
	desktop_port: i32,
}

impl Hooks for Desktops {
	fn message_received(&mut self, _server: &Running, message: &mut Message) -> bool {
		if message.what() != be_proto::AS_GET_DESKTOP as u32 {
			return false;
		}
		// AS_GET_DESKTOP is 0, also the code of a bare reply.
		if message.is_reply() {
			return true;
		}

		let user = message.find_int32("user", 0).unwrap_or(0);
		let version = message.find_int32("version", 0).unwrap_or(0);
		let sender = message.sender_uid();
		let server_uid = unsafe { libc_getuid() };
		let acceptable = server_uid == 0 || (sender != u32::MAX && sender as i32 == user);

		let mut reply = Message::new(0);
		if version != be_proto::wire::AS_PROTOCOL_VERSION as i32 {
			eprintln!("AS_GET_DESKTOP: client speaks protocol {version}");
			reply.set_what(libroot_sys::B_ERROR as u32);
		} else if !acceptable {
			eprintln!("AS_GET_DESKTOP: sender uid {sender} is not user {user}");
			reply.set_what(libroot_sys::B_ERROR as u32);
		} else {
			reply.add_int32("port", self.desktop_port).unwrap();
		}
		if let Err(error) = message.send_reply(&mut reply, Default::default(), None) {
			eprintln!("AS_GET_DESKTOP: reply failed: {error}");
		}
		true
	}

	fn ready_to_run(&mut self) {
		eprintln!(
			"desktop_server: registered, desktop port {}",
			self.desktop_port
		);
	}
}

extern "C" {
	#[link_name = "getuid"]
	fn libc_getuid() -> u32;
}

fn main() {
	let signature = std::env::args()
		.nth(1)
		.unwrap_or_else(|| "application/x-vnd.vos-rust-desktop-test".into());
	let name = CString::new("desktop").unwrap();
	let desktop_port = unsafe { libroot_sys::create_port(100, name.as_ptr()) };

	let mut server = match Server::new(
		&signature,
		Some("picasso"),
		-1,
		false,
		Desktops { desktop_port },
	) {
		Ok(server) => server,
		Err(error) => {
			eprintln!("desktop_server: cannot register {signature}: {error}");
			std::process::exit(1);
		}
	};
	server.run();
}
