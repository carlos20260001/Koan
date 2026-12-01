//! app_server's `Desktop` (src/servers/app/Desktop.cpp) in Rust: one user's
//! desktop, which applications connect to.
//!
//! A port, not a binding. So far: the desktop's port (`d:UID:SCREEN`), the
//! memory it shares read-only with its applications (`d:UID:shared read
//! only`: the system color map, the UI colors, the device scale, dark mode),
//! its applications (`AS_CREATE_APP` makes a [`ServerApp`], which answers
//! the client itself; `AS_DELETE_APP` removes one), and its windows
//! ([`Windows`]: stacking, visible regions, clearing what changes, and the
//! frame buffer they draw into). Screens, workspaces, the decorators and
//! settings come later; until there is a screen, the frame buffer is an
//! off-screen bitmap ([`windows::screen_size`]).
//!
//! One difference from C++ that no client sees: a ServerApp names itself
//! in `AS_DELETE_APP` by its port, not by its thread id (there is no
//! app_server thread id for a Rust thread).

use as_message_looper::{create_port, Dispatch, MessageLooper, DEFAULT_MONITOR_PORT_SIZE};
use as_server_app::{Client, DesktopLink, ServerApp};
use std::sync::Arc;

pub mod windows;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_proto::wire::server_read_only_memory;
use be_status::{check, Error, Result};
use libroot_sys::{area_id, port_id};
use std::ffi::CString;
pub use windows::Windows;

/// The memory a desktop shares read-only with its applications.
struct SharedArea {
	id: area_id,
	memory: *mut server_read_only_memory,
}

// SAFETY: the area is written only by the desktop's looper, under its lock.
unsafe impl Send for SharedArea {}

impl SharedArea {
	/// `create_area()` as Desktop::Init() makes it, filled with
	/// DesktopSettingsPrivate's defaults.
	fn new(user_id: u32) -> Result<Self> {
		let name = CString::new(format!("d:{user_id}:shared read only")).unwrap();
		let size = core::mem::size_of::<server_read_only_memory>();
		let size = (size + libroot_sys::B_PAGE_SIZE as usize - 1)
			& !(libroot_sys::B_PAGE_SIZE as usize - 1);
		let mut address: *mut core::ffi::c_void = core::ptr::null_mut();
		let id = unsafe {
			libroot_sys::create_area(
				name.as_ptr(),
				&mut address,
				libroot_sys::B_ANY_ADDRESS as u32,
				size,
				libroot_sys::B_NO_LOCK as u32,
				(libroot_sys::B_READ_AREA
					| libroot_sys::B_WRITE_AREA
					| libroot_sys::B_CLONEABLE_AREA) as u32,
			)
		};
		check(id)?;
		let area = SharedArea {
			id,
			memory: address.cast(),
		};
		area.set_defaults();
		Ok(area)
	}

	/// DesktopSettingsPrivate::_SetDefaults(), for the shared part.
	fn set_defaults(&self) {
		// SAFETY: the area is ours and at least that large.
		let shared = unsafe { &mut *self.memory };
		shared.colormap = *as_system_palette::system_color_map();
		shared
			.colors
			.copy_from_slice(be_interface_defs::default_colors());
		shared.dark_mode = false;
		// Set from the screen's render scale once there is a screen; one
		// until then.
		shared.device_scale = 1.0;
	}
}

impl Drop for SharedArea {
	fn drop(&mut self) {
		unsafe { libroot_sys::delete_area(self.id) };
	}
}

/// The desktop's state, which its looper's messages change.
struct State {
	port: port_id,
	shared: SharedArea,
	apps: Vec<ServerApp>,
	windows: Arc<Windows>,
}

pub struct Desktop {
	user_id: u32,
	target_screen: Option<String>,
	looper: MessageLooper<State>,
	windows: Arc<Windows>,
}

impl Desktop {
	/// `Desktop(userID, targetScreen)` and `Init()`.
	pub fn new(user_id: u32, target_screen: Option<&str>) -> Result<Self> {
		let name = format!("d:{user_id}:{}", target_screen.unwrap_or("baron"));
		let port = create_port(DEFAULT_MONITOR_PORT_SIZE, &name)?;
		let shared = match SharedArea::new(user_id) {
			Ok(shared) => shared,
			Err(error) => {
				unsafe { libroot_sys::delete_port(port) };
				return Err(error);
			}
		};
		// B_DESKTOP_COLOR, the first color_which being 1
		let desktop_color = be_interface_defs::default_colors()[4];
		let (width, height) = windows::screen_size();
		// Painter needs gFontManager: without it, windows are managed but
		// not drawn (the build host's tests).
		let draw = as_global_font_manager::is_running();
		let windows = Arc::new(Windows::new(width, height, desktop_color, draw));
		let state = State {
			port,
			shared,
			apps: Vec::new(),
			windows: windows.clone(),
		};
		Ok(Desktop {
			user_id,
			target_screen: target_screen.map(String::from),
			looper: MessageLooper::new(&name, port, state),
			windows,
		})
	}

	/// `Run()`.
	pub fn run(&mut self) -> Result<()> {
		self.looper.run()
	}

	pub fn user_id(&self) -> u32 {
		self.user_id
	}

	pub fn target_screen(&self) -> Option<&str> {
		self.target_screen.as_deref()
	}

	/// `MessagePort()`: what `AS_GET_DESKTOP` answers.
	pub fn message_port(&self) -> port_id {
		self.looper.port()
	}

	/// `SharedReadOnlyArea()`.
	pub fn shared_read_only_area(&self) -> area_id {
		self.looper.lock().shared.id
	}

	/// The desktop's windows.
	pub fn windows(&self) -> &Arc<Windows> {
		&self.windows
	}

	/// The signatures of the connected applications.
	pub fn applications(&self) -> Vec<String> {
		self.looper
			.lock()
			.apps
			.iter()
			.map(|app| app.client().signature.clone())
			.collect()
	}

	/// Ends the desktop: its applications, then its looper.
	pub fn quit(&mut self) {
		self.looper.lock().apps.clear();
		self.looper.quit();
	}
}

impl Drop for Desktop {
	fn drop(&mut self) {
		self.quit();
		let port = self.looper.port();
		unsafe { libroot_sys::delete_port(port) };
	}
}

impl Dispatch for State {
	fn dispatch(&mut self, code: i32, link: &mut LinkReceiver) {
		match code {
			be_proto::AS_CREATE_APP => self.create_app(link),
			be_proto::AS_DELETE_APP => {
				// Received only from the ServerApp, when its client is gone.
				let Ok(app_port) = link.read::<port_id>() else {
					return;
				};
				self.apps.retain(|app| app.port() != app_port);
			}
			_ => {
				let name = be_proto::opcode_name(code).unwrap_or("?");
				println!("Desktop: unhandled message code {code} ({name})");
			}
		}
	}

	fn prepare_quit(&mut self) {
		self.apps.clear();
	}
}

impl State {
	/// `AS_CREATE_APP`: a ServerApp for a new BApplication.
	fn create_app(&mut self, link: &mut LinkReceiver) {
		// 1) port_id - receiver port of a regular app
		// 2) port_id - client looper port
		// 3) team_id - app's team ID
		// 4) int32 - handler token of the regular app
		// 5) char * - signature of the regular app
		let fields = (|| -> Result<Client> {
			let reply_port = link.read()?;
			let looper_port = link.read()?;
			let team = link.read()?;
			let token = link.read()?;
			let signature = String::from_utf8_lossy(&link.read_string()?).into_owned();
			Ok(Client {
				reply_port,
				looper_port,
				team,
				token,
				signature,
			})
		})();
		let Ok(client) = fields else { return };

		let desktop = DesktopLink {
			port: self.port,
			shared_read_only_area: self.shared.id,
			windows: self.windows.clone(),
		};
		let reply_port = client.reply_port;
		let started = ServerApp::new(desktop, client).and_then(|mut app| {
			app.run()?;
			Ok(app)
		});
		match started {
			// the ServerApp answers the client itself
			Ok(app) => self.apps.push(app),
			Err(Error(status)) => {
				// it did not, so we do
				let mut reply = LinkSender::new(reply_port);
				let _ = reply
					.start_message(status, 0)
					.and_then(|_| reply.flush(None, false));
			}
		}
	}
}
