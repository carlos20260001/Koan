//! `status_t` as a Rust error, shared by the binding crates.
//!
//! No C++ source corresponds to this crate.

pub use libroot_sys::status_t;

/// An error code (`status_t` below `B_OK`).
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
pub fn check(code: status_t) -> Result<()> {
	if code < libroot_sys::B_OK {
		Err(Error(code))
	} else {
		Ok(())
	}
}

/// `B_INFINITE_TIMEOUT`.
pub const INFINITE_TIMEOUT: libroot_sys::bigtime_t = libroot_sys::B_INFINITE_TIMEOUT;
