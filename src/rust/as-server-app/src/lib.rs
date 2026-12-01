//! app_server's `ServerApp` (src/servers/app/ServerApp.cpp) in Rust: the
//! server side of one `BApplication`.
//!
//! A port, not a binding. What the client sees is the C++ server's: a port
//! named `a<TEAM:LEAF>` that the client's team owns, and as the first
//! message on the client's reply port `B_OK`, that port, the desktop's
//! shared read-only area and the server's team. When the client goes
//! (`B_QUIT_REQUESTED`, or its port fails), the ServerApp asks its desktop
//! to delete it with `AS_DELETE_APP`.
//!
//! Handled so far: `AS_CREATE_WINDOW`, which makes a ServerWindow that
//! answers the window itself. Every other request gets `B_ERROR` if the
//! client waits for a reply, as the C++ ServerApp does with codes it does
//! not know; they come next, one by one.

use as_message_looper::{create_port, post_message, DEFAULT_MONITOR_PORT_SIZE};
use as_server_window::{ServerWindow, WindowRequest};
use as_window::DesktopWindows;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_status::{check, Result};
use be_wire::BRect;
use libroot_sys::{area_id, port_id, team_id};
use std::sync::Arc;
use std::thread::JoinHandle;

/// `kMsgAppQuit` ('appQ'): the server ends the ServerApp.
pub const APP_QUIT: i32 = i32::from_be_bytes(*b"appQ");

/// `B_QUIT_REQUESTED` ('_QRQ'): the client is gone.
const B_QUIT_REQUESTED: i32 = i32::from_be_bytes(*b"_QRQ");

/// The client's side of the connection, as `AS_CREATE_APP` gives it.
#[derive(Debug, Clone)]
pub struct Client {
	/// The port the client reads the server's replies on.
	pub reply_port: port_id,
	/// The `BApplication`'s looper port, for messages to it.
	pub looper_port: port_id,
	pub team: team_id,
	/// The `BApplication`'s handler token.
	pub token: i32,
	pub signature: String,
}

/// What a ServerApp needs of its desktop.
#[derive(Clone)]
pub struct DesktopLink {
	pub port: port_id,
	pub shared_read_only_area: area_id,
	pub windows: Arc<dyn DesktopWindows>,
}

/// The team this process is (`get_thread_info()` of this thread).
pub fn own_team() -> Result<team_id> {
	let mut info = libroot_sys::thread_info::default();
	check(unsafe {
		libroot_sys::_get_thread_info(
			libroot_sys::find_thread(core::ptr::null()),
			&mut info,
			core::mem::size_of::<libroot_sys::thread_info>(),
		)
	})?;
	Ok(info.team)
}

pub struct ServerApp {
	port: port_id,
	client: Client,
	desktop: DesktopLink,
	thread: Option<JoinHandle<()>>,
}

impl ServerApp {
	/// The ServerApp for `client`: its port, owned by the client's team.
	pub fn new(desktop: DesktopLink, mut client: Client) -> Result<Self> {
		if client.signature.is_empty() {
			client.signature = "application/no-signature".into();
		}
		let name = format!("a<{}:{}", client.team, signature_leaf(&client.signature));
		let port = create_port(DEFAULT_MONITOR_PORT_SIZE, &name)?;
		// the client's team owns the port, as the C++ server sets it
		if let Err(error) = check(unsafe { libroot_sys::set_port_owner(port, client.team) }) {
			unsafe { libroot_sys::delete_port(port) };
			return Err(error);
		}
		Ok(ServerApp {
			port,
			client,
			desktop,
			thread: None,
		})
	}

	/// The ServerApp's port: what the client talks to from now on.
	pub fn port(&self) -> port_id {
		self.port
	}

	pub fn client(&self) -> &Client {
		&self.client
	}

	/// `Run()`: the first message to the client, then its requests.
	pub fn run(&mut self) -> Result<()> {
		let server_team = own_team()?;
		let (port, client, desktop) = (self.port, self.client.clone(), self.desktop.clone());
		let name = format!("a:{}:{}", client.team, signature_leaf(&client.signature));
		let thread = std::thread::Builder::new()
			.name(name)
			.spawn(move || message_loop(port, &client, desktop, server_team))
			.map_err(|_| be_status::Error::NO_MEMORY)?;
		self.thread = Some(thread);
		Ok(())
	}

	/// `Quit()`: ends the loop (`kMsgAppQuit`) and waits for it.
	pub fn quit(&mut self) {
		if let Some(thread) = self.thread.take() {
			if post_message(self.port, APP_QUIT, None).is_ok() {
				let _ = thread.join();
			}
		}
	}
}

impl Drop for ServerApp {
	fn drop(&mut self) {
		self.quit();
		unsafe { libroot_sys::delete_port(self.port) };
	}
}

/// `SignatureLeaf()`: the signature past `application/` (its first 12
/// bytes; the C++ one reads past the end of a shorter one).
pub fn signature_leaf(signature: &str) -> &str {
	signature.get(12..).unwrap_or("")
}

/// `_MessageLooper()`.
fn message_loop(port: port_id, client: &Client, desktop: DesktopLink, server_team: team_id) {
	let mut windows: Vec<ServerWindow> = Vec::new();
	// First let's tell the client how to talk with us.
	let mut sender = LinkSender::new(client.reply_port);
	sender.set_target_team(client.team);
	let hello = sender
		.start_message(libroot_sys::B_OK, 0)
		.and_then(|_| sender.attach(&port))
		.and_then(|_| sender.attach(&desktop.shared_read_only_area))
		.and_then(|_| sender.attach(&server_team))
		.and_then(|_| sender.flush(None, false));
	if let Err(error) = hello {
		eprintln!(
			"ServerApp {}: cannot reach the client: {error}",
			client.signature
		);
	}

	let mut receiver = LinkReceiver::new(port);
	loop {
		let code = match receiver.get_next_message(None) {
			Ok(code) if code != B_QUIT_REQUESTED => code,
			_ => {
				// the application is gone: tell the desktop to quit us
				let mut link = LinkSender::new(desktop.port);
				let _ = link
					.start_message(be_proto::AS_DELETE_APP, 0)
					.and_then(|_| link.attach(&port))
					.and_then(|_| link.flush(None, false));
				break;
			}
		};
		// a window whose client deleted it has ended
		windows.retain(|w| w.is_running());
		match code {
			APP_QUIT => break,
			// only sent to shut a test-mode server down
			be_proto::AS_QUIT_APP => {}
			be_proto::AS_CREATE_WINDOW => {
				if let Err((reply_port, status)) =
					create_window(&mut receiver, client, &desktop, &mut windows)
				{
					// the window never ran: tell its client
					let mut reply = LinkSender::new(reply_port);
					let _ = reply
						.start_message(status, 0)
						.and_then(|_| reply.flush(None, false));
				}
			}
			_ => dispatch(code, &mut receiver, &mut sender, client),
		}
	}
	// ~ServerApp(): its windows go with it
	windows.clear();
}

/// `_CreateWindow()` for `AS_CREATE_WINDOW`; the error and the port to send
/// it to if the window does not start.
fn create_window(
	link: &mut LinkReceiver,
	client: &Client,
	desktop: &DesktopLink,
	windows: &mut Vec<ServerWindow>,
) -> core::result::Result<(), (port_id, i32)> {
	// 2) BRect window frame ... 10) const char* title
	let fields = (|| -> Result<(WindowRequest, i32, port_id, port_id)> {
		let frame: BRect = link.read()?;
		let look = link.read()?;
		let feel = link.read()?;
		let flags = link.read()?;
		let workspaces = link.read()?;
		let token = link.read()?;
		let reply_port = link.read()?;
		let looper_port = link.read()?;
		let title = String::from_utf8_lossy(&link.read_string()?).into_owned();
		Ok((
			WindowRequest {
				frame,
				look,
				feel,
				flags,
				workspaces,
				title,
			},
			token,
			reply_port,
			looper_port,
		))
	})();
	let (request, token, reply_port, looper_port) = fields.map_err(|e| (client.reply_port, e.0))?;
	let window_client = as_server_window::Client {
		reply_port,
		looper_port,
		team: client.team,
		token,
	};
	let mut window = ServerWindow::new(desktop.windows.clone(), window_client, &request)
		.map_err(|e| (reply_port, e.0))?;
	window.run().map_err(|e| (reply_port, e.0))?;
	windows.push(window);
	Ok(())
}

/// `_DispatchMessage()`: nothing ported yet.
fn dispatch(code: i32, link: &mut LinkReceiver, reply: &mut LinkSender, client: &Client) {
	let name = be_proto::opcode_name(code).unwrap_or("?");
	println!(
		"ServerApp {} received unhandled message code {code} ({name})",
		client.signature
	);
	if link.needs_reply() {
		// the client is now blocking and waiting for a reply!
		let _ = reply
			.start_message(libroot_sys::B_ERROR, 0)
			.and_then(|_| reply.flush(None, false));
	} else {
		println!("message doesn't need a reply!");
	}
}
