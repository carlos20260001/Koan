//! The app_server link protocol, wire-compatible with libbe's
//! `BPrivate::LinkSender` and `BPrivate::LinkReceiver`
//! (`src/kits/app/LinkSender.cpp`, `LinkReceiver.cpp`).
//!
//! A port message with code `kLinkCode` ('_PTL') carries one or more link
//! messages, each a [`message_header`](be_proto::wire::message_header)
//! (`int32 size; uint32 code; uint32 flags`) and its attachments, packed
//! back to back. [`LinkSender`] batches messages the way the C++ one does
//! (same buffer sizes, the same watermark, data of 64 KiB or more moved
//! through an area) and [`LinkReceiver`] splits them again, so either side
//! can be the C++ or the Rust one. The tests in `be-link-compat` check this
//! byte for byte against the C++ classes.
//!
//! Ports and areas go through a [`Kernel`]: [`OsKernel`] (feature `os`)
//! calls libroot, [`MemKernel`] keeps them in memory for tests.

mod kernel;
mod receiver;
mod sender;
mod types;
mod wire;

#[cfg(feature = "os")]
pub use kernel::OsKernel;
pub use kernel::{Kernel, MemKernel, PortMessage};
pub use receiver::LinkReceiver;
pub use sender::LinkSender;
pub use types::{AffineTransform, Gradient, GradientKind, Region, Shape};
pub use wire::{FromWire, ToWire};

pub use be_proto::wire::{clipping_rect, rgb_color, BPoint, BRect};
pub use libroot_sys::{
	area_id, bigtime_t, port_cap_in, port_cap_out, port_id, port_message_info, status_t, team_id,
};

use be_proto::wire as proto;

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
}

impl core::fmt::Display for Error {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		write!(f, "status {}", self.0)
	}
}

impl std::error::Error for Error {}

pub(crate) fn status(code: status_t) -> Result<()> {
	if code < libroot_sys::B_OK {
		Err(Error(code))
	} else {
		Ok(())
	}
}

pub(crate) fn code_of(result: Result<()>) -> status_t {
	match result {
		Ok(()) => libroot_sys::B_OK,
		Err(Error(code)) => code,
	}
}

/// `B_INFINITE_TIMEOUT`.
pub const INFINITE_TIMEOUT: bigtime_t = libroot_sys::B_INFINITE_TIMEOUT;

pub(crate) const PAGE_SIZE: usize = libroot_sys::B_PAGE_SIZE as usize;
pub(crate) const HEADER_SIZE: usize = core::mem::size_of::<proto::message_header>();
pub(crate) const INITIAL_BUFFER_SIZE: usize = proto::kInitialBufferSize;
pub(crate) const MAX_BUFFER_SIZE: usize = proto::kMaxBufferSize;
pub(crate) const LINK_CODE: i32 = proto::kLinkCode;
pub(crate) const NEEDS_REPLY: u32 = proto::kNeedsReply;
