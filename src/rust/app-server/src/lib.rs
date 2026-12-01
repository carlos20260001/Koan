//! app_server's `AppServer` (src/servers/app/AppServer.cpp) in Rust: the
//! registered server application that hands each user a desktop.
//!
//! A port, not a binding. [`AppServer::get_desktop`] is `AS_GET_DESKTOP`
//! as the C++ server answers it (protocol version, the sender's uid against
//! the requested user unless the server runs as root, a desktop found or
//! made); [`Hooks`] puts it behind be-server's `BServer`.

use as_desktop::Desktop;
use be_message::Message;
use be_server::Running;
use be_status::{Error, Result};
use libroot_sys::port_id;

/// The signature app_server registers, and clients look for.
pub const SIGNATURE: &str = "application/x-vnd.vos-app_server";

/// `AppServer`'s desktops.
#[derive(Default)]
pub struct AppServer {
	desktops: Vec<Desktop>,
	/// The uid the server runs as (`getuid()`).
	server_uid: u32,
}

/// Why `AS_GET_DESKTOP` is refused.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Refusal {
	/// The client speaks another protocol version.
	Version(i32),
	/// The sender is not the user it asks for.
	User { sender: u32, requested: i32 },
	/// The desktop could not be made.
	Desktop(Error),
}

impl AppServer {
	pub fn new(server_uid: u32) -> Self {
		AppServer {
			desktops: Vec::new(),
			server_uid,
		}
	}

	/// `AS_GET_DESKTOP`: the port of `user`'s desktop on `target_screen`.
	/// `sender_uid` is the kernel's word for who sent the request
	/// (`u32::MAX` when unknown).
	pub fn get_desktop(
		&mut self,
		user: i32,
		version: i32,
		target_screen: Option<&str>,
		sender_uid: u32,
	) -> core::result::Result<port_id, Refusal> {
		let acceptable =
			self.server_uid == 0 || (sender_uid != u32::MAX && sender_uid as i32 == user);
		if version != be_proto::wire::AS_PROTOCOL_VERSION as i32 {
			eprintln!(
				"Application for user {user} does not support the current server protocol ({version})."
			);
			return Err(Refusal::Version(version));
		}
		if !acceptable {
			eprintln!("AS_GET_DESKTOP: sender uid {sender_uid} does not match requested user {user}; refusing.");
			return Err(Refusal::User {
				sender: sender_uid,
				requested: user,
			});
		}
		if let Some(desktop) = self.find_desktop(user as u32, target_screen) {
			return Ok(desktop.message_port());
		}
		self.create_desktop(user as u32, target_screen)
			.map_err(Refusal::Desktop)
	}

	/// `_FindDesktop()`.
	fn find_desktop(&self, user: u32, target_screen: Option<&str>) -> Option<&Desktop> {
		self.desktops.iter().find(|d| {
			d.user_id() == user && (target_screen.is_none() || d.target_screen() == target_screen)
		})
	}

	/// `_CreateDesktop()`.
	fn create_desktop(&mut self, user: u32, target_screen: Option<&str>) -> Result<port_id> {
		let mut desktop = Desktop::new(user, target_screen).inspect_err(|error| {
			eprintln!("Cannot initialize Desktop object: {error}");
		})?;
		desktop.run()?;
		let port = desktop.message_port();
		self.desktops.push(desktop);
		Ok(port)
	}

	pub fn desktops(&self) -> &[Desktop] {
		&self.desktops
	}

	/// `QuitRequested()`: ends every desktop.
	pub fn quit_desktops(&mut self) {
		self.desktops.clear();
	}
}

/// `AppServer::MessageReceived()`, as be-server hooks.
pub struct Hooks(pub AppServer);

impl be_server::Hooks for Hooks {
	fn message_received(&mut self, _server: &Running, message: &mut Message) -> bool {
		if message.what() != be_proto::AS_GET_DESKTOP as u32 {
			// We don't allow application scripting
			return false;
		}
		// AS_GET_DESKTOP is 0, the code of a bare reply to an asynchronous
		// send from this team.
		if message.is_reply() {
			return true;
		}
		let user = message.find_int32("user", 0).unwrap_or(0);
		let version = message.find_int32("version", 0).unwrap_or(0);
		let target = message
			.find_string("target", 0)
			.ok()
			.map(|s| String::from_utf8_lossy(s).into_owned());
		let sender = message.sender_uid();

		let mut reply = Message::new(0);
		match self.0.get_desktop(user, version, target.as_deref(), sender) {
			Ok(port) => {
				let _ = reply.add_int32("port", port);
			}
			Err(_) => reply.set_what(libroot_sys::B_ERROR as u32),
		}
		let _ = message.send_reply(&mut reply, Default::default(), None);
		true
	}

	fn quit_requested(&mut self) -> bool {
		self.0.quit_desktops();
		true
	}
}
