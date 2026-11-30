//! Ports and areas the way libbe's messaging code reaches them, behind a
//! [`Kernel`] trait: [`OsKernel`] (feature `os`) calls libroot,
//! [`MemKernel`] keeps them in memory for tests. Also the `status_t`
//! error type the messaging crates share.
//!
//! No C++ source corresponds to this crate: it is the libroot side of
//! LinkSender.cpp, LinkReceiver.cpp and Message.cpp.

mod kernel;

#[cfg(feature = "os")]
pub use kernel::OsKernel;
pub use kernel::{Kernel, MemKernel, PortMessage};

pub use libroot_sys::{
	area_id, bigtime_t, port_cap_in, port_cap_out, port_id, port_message_info, status_t, team_id,
};

/// A Haiku error code (`status_t` below `B_OK`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Error(pub status_t);

pub type Result<T> = core::result::Result<T, Error>;

impl Error {
	pub const ERROR: Error = Error(libroot_sys::B_ERROR);
	pub const NO_MEMORY: Error = Error(libroot_sys::B_NO_MEMORY);
	pub const BAD_VALUE: Error = Error(libroot_sys::B_BAD_VALUE);
	pub const NO_INIT: Error = Error(libroot_sys::B_NO_INIT);
	pub const BUFFER_OVERFLOW: Error = Error(libroot_sys::B_BUFFER_OVERFLOW);
	pub const INTERRUPTED: Error = Error(libroot_sys::B_INTERRUPTED);
	pub const WOULD_BLOCK: Error = Error(libroot_sys::B_WOULD_BLOCK);
	pub const TIMED_OUT: Error = Error(libroot_sys::B_TIMED_OUT);
	pub const BAD_INDEX: Error = Error(libroot_sys::B_BAD_INDEX);
	pub const BAD_TYPE: Error = Error(libroot_sys::B_BAD_TYPE);
	pub const NAME_NOT_FOUND: Error = Error(libroot_sys::B_NAME_NOT_FOUND);
	pub const BAD_PORT_ID: Error = Error(libroot_sys::B_BAD_PORT_ID);
	pub const NOT_A_MESSAGE: Error = Error(libroot_sys::B_NOT_A_MESSAGE);
}

impl core::fmt::Display for Error {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		write!(f, "status {}", self.0)
	}
}

impl std::error::Error for Error {}

/// `Err` for a `status_t` below `B_OK`.
pub fn status(code: status_t) -> Result<()> {
	if code < libroot_sys::B_OK {
		Err(Error(code))
	} else {
		Ok(())
	}
}

/// The `status_t` of a result: `B_OK` or the error.
pub fn code_of(result: Result<()>) -> status_t {
	match result {
		Ok(()) => libroot_sys::B_OK,
		Err(Error(code)) => code,
	}
}

/// `B_INFINITE_TIMEOUT`.
pub const INFINITE_TIMEOUT: bigtime_t = libroot_sys::B_INFINITE_TIMEOUT;

/// `B_PAGE_SIZE`.
pub const PAGE_SIZE: usize = libroot_sys::B_PAGE_SIZE as usize;
