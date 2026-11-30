//! Bindings to libbe's `BServer` (src/kits/app/Server.cpp), a
//! `BApplication` for servers: a registered application whose messages are
//! handled in Rust.
//!
//! Creating a [`Server`] registers its signature with the registrar, as
//! the C++ app_server's `AppServer` does with
//! `application/x-vnd.vos-app_server`; that is how a client's
//! `BMessenger(signature)` finds it and its first `AS_GET_DESKTOP` arrives.
//! [`Server::run`] runs the looper in the calling thread and hands each
//! message to [`Hooks::message_received`].

use be_message::Message;
use be_messenger::Messenger;
use be_status::{check, Error, Result};
use core::ffi::{c_char, c_void};
use libroot_sys::{port_id, status_t, thread_id};
use std::ffi::CString;

/// What a server does with its looper's events. Every hook runs in the
/// thread that called [`Server::run`].
pub trait Hooks {
	/// A message for the server. Return `false` to leave it to
	/// `BServer::MessageReceived()` (which answers what libbe knows and
	/// drops the rest). `server` reaches the running server, to keep the
	/// message for later or post another.
	fn message_received(&mut self, server: &Running, message: &mut Message) -> bool;

	/// `ReadyToRun()`: the looper is about to take its first message.
	fn ready_to_run(&mut self) {}

	/// `QuitRequested()`: whether the server may quit.
	fn quit_requested(&mut self) -> bool {
		true
	}
}

#[repr(C)]
struct RawHooks {
	cookie: *mut c_void,
	message: extern "C" fn(*mut c_void, *mut c_void) -> bool,
	ready: extern "C" fn(*mut c_void),
	quit_requested: extern "C" fn(*mut c_void) -> bool,
}

type Raw = *mut c_void;

/// `B_QUIT_REQUESTED` (AppDefs.h).
pub const B_QUIT_REQUESTED: u32 = u32::from_be_bytes(*b"_QRQ");

extern "C" {
	fn be_server_new(
		signature: *const c_char,
		looper_name: *const c_char,
		port: port_id,
		init_gui: bool,
		error: *mut status_t,
		hooks: *const RawHooks,
	) -> Raw;
	fn be_server_delete(s: Raw);
	fn be_server_run(s: Raw) -> thread_id;
	fn be_server_init_gui_context(s: Raw) -> status_t;
	fn be_server_post_message(s: Raw, message: *mut c_void) -> status_t;
	fn be_server_messenger(s: Raw) -> *mut c_void;
	fn be_server_detach_current_message(s: Raw) -> *mut c_void;
}

/// The running server, as its hooks see it.
pub struct Running {
	raw: Raw,
}

impl Running {
	/// `DetachCurrentMessage()`: takes the message being handled, to
	/// answer it later. The `&mut Message` the hook got must not be used
	/// afterwards.
	pub fn detach_current_message(&self) -> Option<Message> {
		let raw = unsafe { be_server_detach_current_message(self.raw) };
		// SAFETY: the looper gives up the message to the caller.
		(!raw.is_null()).then(|| unsafe { Message::from_raw(raw) })
	}

	/// `PostMessage()`: a copy of `message` into the server's own queue.
	pub fn post_message(&self, message: &mut Message) -> Result<()> {
		check(unsafe { be_server_post_message(self.raw, message.as_raw()) })
	}

	/// A messenger that reaches the server.
	pub fn messenger(&self) -> Messenger {
		let raw = unsafe { be_server_messenger(self.raw) };
		assert!(!raw.is_null(), "out of memory");
		// SAFETY: a new BMessenger the shim allocated for us.
		unsafe { Messenger::from_raw(raw) }
	}
}

/// What the C side's cookie points at.
struct State {
	hooks: Box<dyn Hooks>,
	running: Running,
}

/// Runs a hook; a panic must not unwind into libbe.
fn guard<R>(f: impl FnOnce() -> R) -> R {
	match std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)) {
		Ok(r) => r,
		Err(_) => {
			eprintln!("be-server: a hook panicked; aborting");
			std::process::abort();
		}
	}
}

extern "C" fn on_message(cookie: *mut c_void, message: *mut c_void) -> bool {
	guard(|| {
		// SAFETY: cookie is the State the Server owns; message is the
		// BMessage the looper is dispatching, valid for this call.
		let state = unsafe { &mut *(cookie as *mut State) };
		let mut message = unsafe { Message::borrow_raw(message) };
		state.hooks.message_received(&state.running, &mut message)
	})
}

extern "C" fn on_ready(cookie: *mut c_void) {
	guard(|| unsafe { &mut *(cookie as *mut State) }.hooks.ready_to_run())
}

extern "C" fn on_quit_requested(cookie: *mut c_void) -> bool {
	guard(|| {
		unsafe { &mut *(cookie as *mut State) }
			.hooks
			.quit_requested()
	})
}

/// A registered `BServer`.
pub struct Server {
	raw: Raw,
	// Boxed: an address that stays put, for the C side's cookie.
	state: Box<State>,
}

impl Server {
	/// `BServer(signature, looperName, port, initGUI, &error)`: registers
	/// `signature` and makes the server's looper (on `port`, or a new one
	/// for -1). `init_gui` connects it to app_server, which app_server
	/// itself does not want.
	pub fn new(
		signature: &str,
		looper_name: Option<&str>,
		port: port_id,
		init_gui: bool,
		hooks: impl Hooks + 'static,
	) -> Result<Server> {
		let signature = CString::new(signature).map_err(|_| Error::BAD_VALUE)?;
		let looper_name = looper_name
			.map(CString::new)
			.transpose()
			.map_err(|_| Error::BAD_VALUE)?;
		let mut state = Box::new(State {
			hooks: Box::new(hooks),
			running: Running {
				raw: core::ptr::null_mut(),
			},
		});
		let raw_hooks = RawHooks {
			cookie: &mut *state as *mut State as *mut c_void,
			message: on_message,
			ready: on_ready,
			quit_requested: on_quit_requested,
		};
		let mut error = libroot_sys::B_OK;
		let raw = unsafe {
			be_server_new(
				signature.as_ptr(),
				looper_name
					.as_ref()
					.map_or(core::ptr::null(), |n| n.as_ptr()),
				port,
				init_gui,
				&mut error,
				&raw_hooks,
			)
		};
		if raw.is_null() {
			return Err(Error::NO_MEMORY);
		}
		state.running.raw = raw;
		let server = Server { raw, state };
		check(error)?;
		Ok(server)
	}

	/// `Run()`: handles messages in this thread until the server quits.
	pub fn run(&mut self) -> thread_id {
		unsafe { be_server_run(self.raw) }
	}

	/// `InitGUIContext()`: connects to app_server after all.
	pub fn init_gui_context(&mut self) -> Result<()> {
		check(unsafe { be_server_init_gui_context(self.raw) })
	}

	/// `PostMessage()`: a copy of `message` into the server's own queue.
	pub fn post_message(&self, message: &mut Message) -> Result<()> {
		self.state.running.post_message(message)
	}

	/// Asks the server to quit (`B_QUIT_REQUESTED`).
	pub fn post_quit(&self) -> Result<()> {
		self.post_message(&mut Message::new(B_QUIT_REQUESTED))
	}

	/// A messenger that reaches the server.
	pub fn messenger(&self) -> Messenger {
		self.state.running.messenger()
	}
}

impl Drop for Server {
	fn drop(&mut self) {
		unsafe { be_server_delete(self.raw) }
	}
}
