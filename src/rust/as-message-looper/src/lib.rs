//! app_server's `MessageLooper` (src/servers/app/MessageLooper.cpp) in
//! Rust: a thread reading link messages from a port and handing each to its
//! owner under the looper's lock. Desktop and ServerApp windows are
//! loopers; ServerApp has a loop of its own.
//!
//! A port, not a binding: this is the server's own code, which the Rust
//! server reimplements. What crosses the port is libbe's link protocol
//! (be-link-sender, be-link-receiver).

use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_status::{check, Error, Result};
use libroot_sys::{bigtime_t, port_id};
use std::ffi::CString;
use std::sync::{Arc, Mutex, MutexGuard};
use std::thread::JoinHandle;

/// `kMsgQuitLooper` ('quit'): ends the loop.
pub const QUIT_LOOPER: i32 = i32::from_be_bytes(*b"quit");

/// `DEFAULT_MONITOR_PORT_SIZE` (ServerConfig.h): the queue of a looper's
/// port.
pub const DEFAULT_MONITOR_PORT_SIZE: i32 = 50;

/// `create_port()`, as the loopers make theirs.
pub fn create_port(capacity: i32, name: &str) -> Result<port_id> {
	let name = CString::new(name).map_err(|_| Error::BAD_VALUE)?;
	let port = unsafe { libroot_sys::create_port(capacity, name.as_ptr()) };
	check(port)?;
	Ok(port)
}

/// `PostMessage(code)`: a link message with no attachments.
pub fn post_message(port: port_id, code: i32, timeout: Option<bigtime_t>) -> Result<()> {
	let mut link = LinkSender::new(port);
	link.start_message(code, 0)?;
	link.flush(timeout, false)
}

/// What a looper does with its messages.
pub trait Dispatch: Send + 'static {
	/// `_DispatchMessage()`: one message, its attachments in `link`.
	fn dispatch(&mut self, code: i32, link: &mut LinkReceiver);

	/// `_PrepareQuit()`: the loop is about to end.
	fn prepare_quit(&mut self) {}
}

/// A running `MessageLooper`.
pub struct MessageLooper<D: Dispatch> {
	name: String,
	port: port_id,
	state: Arc<Mutex<D>>,
	thread: Option<JoinHandle<()>>,
}

impl<D: Dispatch> MessageLooper<D> {
	/// A looper reading `port` (which it does not own), named `name`.
	pub fn new(name: &str, port: port_id, state: D) -> Self {
		MessageLooper {
			name: name.to_string(),
			port,
			state: Arc::new(Mutex::new(state)),
			thread: None,
		}
	}

	pub fn port(&self) -> port_id {
		self.port
	}

	pub fn name(&self) -> &str {
		&self.name
	}

	/// `Lock()`: the looper's state, as its messages see it.
	pub fn lock(&self) -> MutexGuard<'_, D> {
		self.state.lock().unwrap_or_else(|e| e.into_inner())
	}

	/// `Run()`: starts the thread.
	pub fn run(&mut self) -> Result<()> {
		if self.thread.is_some() {
			return Ok(());
		}
		let (port, name, state) = (self.port, self.name.clone(), self.state.clone());
		let thread = std::thread::Builder::new()
			.name(name.clone())
			.spawn(move || message_loop(port, &name, &state))
			.map_err(|_| Error::NO_MEMORY)?;
		self.thread = Some(thread);
		Ok(())
	}

	/// `Quit()` from another thread: posts `kMsgQuitLooper` and waits for
	/// the loop to end.
	pub fn quit(&mut self) {
		if let Some(thread) = self.thread.take() {
			if post_message(self.port, QUIT_LOOPER, None).is_ok() {
				let _ = thread.join();
			}
		}
	}
}

impl<D: Dispatch> Drop for MessageLooper<D> {
	fn drop(&mut self) {
		self.quit();
	}
}

/// `_MessageLooper()`.
fn message_loop<D: Dispatch>(port: port_id, name: &str, state: &Mutex<D>) {
	let mut receiver = LinkReceiver::new(port);
	loop {
		let code =
			match receiver.get_next_message(None) {
				Ok(code) => code,
				Err(error) => {
					// that shouldn't happen, it's our port
					eprintln!("MessageLooper \"{name}\": Someone deleted our message port {port}, {error}!");
					break;
				}
			};
		let mut state = state.lock().unwrap_or_else(|e| e.into_inner());
		if code == QUIT_LOOPER {
			state.prepare_quit();
			break;
		}
		state.dispatch(code, &mut receiver);
	}
}
