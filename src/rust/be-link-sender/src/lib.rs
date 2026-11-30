//! Bindings to libbe's `BPrivate::LinkSender`
//! (src/kits/app/LinkSender.cpp): app_server's link protocol, sending side.
//! Every call goes to libbe.

use be_region::Region;
use be_status::{check, Result, INFINITE_TIMEOUT};
use be_wire::{AffineTransform, Gradient, RawGradient, RawStop, Shape, ToWire};
use core::ffi::{c_char, c_void};
use libroot_sys::{bigtime_t, port_cap_in, port_id, status_t, team_id};

type Raw = *mut c_void;

extern "C" {
	fn be_link_sender_new(port: port_id) -> Raw;
	fn be_link_sender_delete(s: Raw);
	fn be_link_sender_set_port(s: Raw, port: port_id);
	fn be_link_sender_port(s: Raw) -> port_id;
	fn be_link_sender_target_team(s: Raw) -> team_id;
	fn be_link_sender_set_target_team(s: Raw, team: team_id);
	fn be_link_sender_start_message(s: Raw, code: i32, min_size: usize) -> status_t;
	fn be_link_sender_end_message(s: Raw, needs_reply: bool) -> status_t;
	fn be_link_sender_cancel_message(s: Raw);
	fn be_link_sender_flush(s: Raw, timeout: bigtime_t, needs_reply: bool) -> status_t;
	fn be_link_sender_attach(s: Raw, data: *const c_void, size: usize) -> status_t;
	fn be_link_sender_attach_string(s: Raw, string: *const c_char, length: i32) -> status_t;
	fn be_link_sender_attach_region(s: Raw, region: *mut c_void) -> status_t;
	fn be_link_sender_attach_shape(
		s: Raw,
		ops: *const u32,
		op_count: i32,
		points: *const c_void,
		point_count: i32,
	) -> status_t;
	fn be_link_sender_attach_gradient(s: Raw, g: *const RawGradient) -> status_t;
	fn be_link_sender_attach_affine_transform(s: Raw, matrix: *const f64) -> status_t;
	fn be_link_sender_attach_vref_caps(s: Raw, caps: *const port_cap_in, count: usize) -> status_t;
	fn be_link_sender_has_vref_caps(s: Raw) -> bool;
}

/// An owned `LinkSender` writing to a port.
pub struct LinkSender(Raw);

// SAFETY: a LinkSender has no thread affinity.
unsafe impl Send for LinkSender {}

impl LinkSender {
	pub fn new(port: port_id) -> Self {
		let raw = unsafe { be_link_sender_new(port) };
		assert!(!raw.is_null(), "out of memory");
		LinkSender(raw)
	}

	pub fn port(&self) -> port_id {
		unsafe { be_link_sender_port(self.0) }
	}

	pub fn set_port(&mut self, port: port_id) {
		unsafe { be_link_sender_set_port(self.0, port) }
	}

	pub fn target_team(&self) -> team_id {
		unsafe { be_link_sender_target_team(self.0) }
	}

	pub fn set_target_team(&mut self, team: team_id) {
		unsafe { be_link_sender_set_target_team(self.0, team) }
	}

	/// `StartMessage()`.
	pub fn start_message(&mut self, code: i32, min_size: usize) -> Result<()> {
		check(unsafe { be_link_sender_start_message(self.0, code, min_size) })
	}

	/// `EndMessage()`.
	pub fn end_message(&mut self, needs_reply: bool) -> Result<()> {
		check(unsafe { be_link_sender_end_message(self.0, needs_reply) })
	}

	/// `CancelMessage()`.
	pub fn cancel_message(&mut self) {
		unsafe { be_link_sender_cancel_message(self.0) }
	}

	/// `Flush()`. `timeout` is relative; `None` waits.
	pub fn flush(&mut self, timeout: Option<bigtime_t>, needs_reply: bool) -> Result<()> {
		check(unsafe {
			be_link_sender_flush(self.0, timeout.unwrap_or(INFINITE_TIMEOUT), needs_reply)
		})
	}

	/// `Attach(data, size)`.
	pub fn attach_bytes(&mut self, data: &[u8]) -> Result<()> {
		check(unsafe { be_link_sender_attach(self.0, data.as_ptr().cast(), data.len()) })
	}

	/// `Attach<T>()`: a plain value as its bytes.
	pub fn attach<T: ToWire>(&mut self, value: &T) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.attach_bytes(&bytes)
	}

	/// `AttachString()`. libbe reads the string up to its first NUL;
	/// `max_length` is its `length` argument (`None` for -1).
	pub fn attach_string(&mut self, string: &[u8], max_length: Option<usize>) -> Result<()> {
		let mut c = string.to_vec();
		c.push(0);
		let length = max_length.map_or(-1, |l| l.min(i32::MAX as usize) as i32);
		check(unsafe { be_link_sender_attach_string(self.0, c.as_ptr().cast(), length) })
	}

	/// `AttachRegion()`.
	pub fn attach_region(&mut self, region: &Region) -> Result<()> {
		check(unsafe { be_link_sender_attach_region(self.0, region.as_raw()) })
	}

	/// `AttachShape()` of a `BShape` holding `shape`.
	pub fn attach_shape(&mut self, shape: &Shape) -> Result<()> {
		check(unsafe {
			be_link_sender_attach_shape(
				self.0,
				shape.ops.as_ptr(),
				shape.ops.len() as i32,
				shape.points.as_ptr().cast(),
				shape.points.len() as i32,
			)
		})
	}

	/// `AttachGradient()` of a `BGradient` holding `gradient`.
	pub fn attach_gradient(&mut self, gradient: &Gradient) -> Result<()> {
		let stops: Vec<RawStop> = gradient
			.stops
			.iter()
			.map(|&(color, offset)| RawStop { color, offset })
			.collect();
		let (kind, params) = gradient.kind.to_raw();
		let raw = RawGradient {
			kind,
			stop_count: stops.len() as i32,
			stops: stops.as_ptr(),
			params,
		};
		check(unsafe { be_link_sender_attach_gradient(self.0, &raw) })
	}

	/// `AttachAffineTransform()`.
	pub fn attach_affine_transform(&mut self, transform: &AffineTransform) -> Result<()> {
		check(unsafe { be_link_sender_attach_affine_transform(self.0, transform.as_ptr()) })
	}

	/// `AttachVRefCaps()`: caps that travel with the next flush.
	pub fn attach_vref_caps(&mut self, caps: &[port_cap_in]) -> Result<()> {
		check(unsafe { be_link_sender_attach_vref_caps(self.0, caps.as_ptr(), caps.len()) })
	}

	pub fn has_vref_caps(&self) -> bool {
		unsafe { be_link_sender_has_vref_caps(self.0) }
	}
}

impl Drop for LinkSender {
	fn drop(&mut self) {
		unsafe { be_link_sender_delete(self.0) }
	}
}
