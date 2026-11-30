//! Bindings to libbe's `BMessenger` (src/kits/app/Messenger.cpp): a
//! message target, and sending to it, with or without waiting for the
//! reply. Every call goes to libbe.

use be_message::{Message, Target};
use be_status::{check, Error, Result, INFINITE_TIMEOUT};
use core::ffi::{c_char, c_void};
use libroot_sys::{bigtime_t, status_t, team_id};
use std::ffi::CString;

type Raw = *mut c_void;

extern "C" {
	fn be_messenger_new() -> Raw;
	fn be_messenger_new_target(target: Target) -> Raw;
	fn be_messenger_new_signature(
		signature: *const c_char,
		team: team_id,
		result: *mut status_t,
	) -> Raw;
	fn be_messenger_clone(other: Raw) -> Raw;
	fn be_messenger_delete(m: Raw);
	fn be_messenger_assign(m: Raw, other: Raw);
	fn be_messenger_equals(m: Raw, other: Raw) -> bool;
	fn be_messenger_target(m: Raw, target: *mut Target);
	fn be_messenger_is_valid(m: Raw) -> bool;
	fn be_messenger_team(m: Raw) -> team_id;
	fn be_messenger_is_target_local(m: Raw) -> bool;
	fn be_messenger_hash_value(m: Raw) -> u32;
	fn be_messenger_send(
		m: Raw,
		message: *mut c_void,
		reply_to: Raw,
		timeout: bigtime_t,
	) -> status_t;
	fn be_messenger_send_and_wait(
		m: Raw,
		message: *mut c_void,
		reply: *mut c_void,
		delivery_timeout: bigtime_t,
		reply_timeout: bigtime_t,
	) -> status_t;
}

fn owned(raw: Raw) -> Messenger {
	assert!(!raw.is_null(), "out of memory");
	Messenger(raw)
}

/// An owned `BMessenger`.
pub struct Messenger(Raw);

// SAFETY: a BMessenger is three ids; its const members do not change it.
unsafe impl Send for Messenger {}
unsafe impl Sync for Messenger {}

impl Messenger {
	/// `BMessenger()`: no target.
	pub fn new() -> Self {
		owned(unsafe { be_messenger_new() })
	}

	/// A messenger for a port, handler token and team.
	pub fn from_target(target: Target) -> Self {
		owned(unsafe { be_messenger_new_target(target) })
	}

	/// `BMessenger(signature, team)`: the running application with that
	/// signature (and team, unless -1), as the roster knows it.
	pub fn for_signature(signature: &str, team: team_id) -> Result<Self> {
		let signature = CString::new(signature).map_err(|_| Error::BAD_VALUE)?;
		let mut result = libroot_sys::B_OK;
		let messenger =
			owned(unsafe { be_messenger_new_signature(signature.as_ptr(), team, &mut result) });
		check(result)?;
		Ok(messenger)
	}

	/// Takes ownership of a `BMessenger*` allocated by libbe.
	///
	/// # Safety
	/// `raw` is a valid `BMessenger*` nobody else deletes.
	pub unsafe fn from_raw(raw: *mut c_void) -> Self {
		owned(raw)
	}

	/// The `BMessenger*` for passing to other libbe bindings.
	pub fn as_raw(&self) -> *mut c_void {
		self.0
	}

	/// Port, handler token and team.
	pub fn target(&self) -> Target {
		let mut target = Target::default();
		unsafe { be_messenger_target(self.0, &mut target) };
		target
	}

	/// `IsValid()`: the port exists.
	pub fn is_valid(&self) -> bool {
		unsafe { be_messenger_is_valid(self.0) }
	}

	pub fn team(&self) -> team_id {
		unsafe { be_messenger_team(self.0) }
	}

	pub fn is_target_local(&self) -> bool {
		unsafe { be_messenger_is_target_local(self.0) }
	}

	pub fn hash_value(&self) -> u32 {
		unsafe { be_messenger_hash_value(self.0) }
	}

	/// `SendMessage(message, replyTo, timeout)`: sends and returns. With no
	/// `reply_to`, replies go to `be_app_messenger`. `timeout` is relative;
	/// `None` waits.
	pub fn send(
		&self,
		message: &mut Message,
		reply_to: Option<&Messenger>,
		timeout: Option<bigtime_t>,
	) -> Result<()> {
		let reply_to = reply_to.map_or(core::ptr::null_mut(), |m| m.0);
		check(unsafe {
			be_messenger_send(
				self.0,
				message.as_raw(),
				reply_to,
				timeout.unwrap_or(INFINITE_TIMEOUT),
			)
		})
	}

	/// `SendMessage(message, reply, ...)`: sends and waits for the reply.
	pub fn send_and_wait(
		&self,
		message: &mut Message,
		delivery_timeout: Option<bigtime_t>,
		reply_timeout: Option<bigtime_t>,
	) -> Result<Message> {
		let reply = Message::new(0);
		check(unsafe {
			be_messenger_send_and_wait(
				self.0,
				message.as_raw(),
				reply.as_raw(),
				delivery_timeout.unwrap_or(INFINITE_TIMEOUT),
				reply_timeout.unwrap_or(INFINITE_TIMEOUT),
			)
		})?;
		Ok(reply)
	}
}

impl Default for Messenger {
	fn default() -> Self {
		Messenger::new()
	}
}

impl Clone for Messenger {
	fn clone(&self) -> Self {
		owned(unsafe { be_messenger_clone(self.0) })
	}

	fn clone_from(&mut self, source: &Self) {
		unsafe { be_messenger_assign(self.0, source.0) }
	}
}

impl PartialEq for Messenger {
	fn eq(&self, other: &Self) -> bool {
		unsafe { be_messenger_equals(self.0, other.0) }
	}
}

impl Eq for Messenger {}

impl core::fmt::Debug for Messenger {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		f.debug_tuple("Messenger").field(&self.target()).finish()
	}
}

impl Drop for Messenger {
	fn drop(&mut self) {
		unsafe { be_messenger_delete(self.0) }
	}
}
