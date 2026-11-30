//! `BPrivate::LinkSender` (src/kits/app/LinkSender.cpp) in Rust.
//!
//! Same buffer, same rules: the buffer starts at `kInitialBufferSize` and
//! grows in pages up to `kMaxBufferSize`; a message started past the
//! watermark, or that does not fit, flushes the finished ones first; an
//! attachment of `kMaxBufferSize` bytes or more travels in an area whose id
//! takes its place. What reaches the port is byte for byte what the C++
//! class writes for the same calls.

use be_kernel::{bigtime_t, code_of, port_cap_in, port_id, status_t, team_id, Error, Result};
use be_kernel::{Kernel, PAGE_SIZE};
use be_wire::{AffineTransform, Gradient, GradientKind, Region, Shape, ToWire};

const HEADER_SIZE: usize = core::mem::size_of::<be_proto::wire::message_header>();
const INITIAL_BUFFER_SIZE: usize = be_proto::wire::kInitialBufferSize;
const MAX_BUFFER_SIZE: usize = be_proto::wire::kMaxBufferSize;
const LINK_CODE: i32 = be_proto::wire::kLinkCode;
const NEEDS_REPLY: u32 = be_proto::wire::kNeedsReply;

const MAX_STRING_SIZE: usize = 4096;
/// A message started after this mark flushes the buffer first.
const WATERMARK: usize = INITIAL_BUFFER_SIZE - 24;

pub struct LinkSender<K: Kernel> {
	kernel: K,
	port: port_id,
	target_team: team_id,

	buffer: Vec<u8>,
	current_end: usize,
	current_start: usize,
	current_status: status_t,

	pending_caps: Vec<port_cap_in>,
}

impl<K: Kernel> LinkSender<K> {
	pub fn new(kernel: K, port: port_id) -> Self {
		LinkSender {
			kernel,
			port,
			target_team: -1,
			buffer: Vec::new(),
			current_end: 0,
			current_start: 0,
			current_status: libroot_sys::B_OK,
			pending_caps: Vec::new(),
		}
	}

	pub fn kernel(&self) -> &K {
		&self.kernel
	}

	pub fn port(&self) -> port_id {
		self.port
	}

	pub fn set_port(&mut self, port: port_id) {
		self.port = port;
	}

	pub fn target_team(&self) -> team_id {
		self.target_team
	}

	pub fn set_target_team(&mut self, team: team_id) {
		self.target_team = team;
	}

	fn space_left(&self) -> usize {
		self.buffer.len() - self.current_end
	}

	fn current_message_size(&self) -> usize {
		self.current_end - self.current_start
	}

	fn status(&self) -> Result<()> {
		be_kernel::status(self.current_status)
	}

	fn fail(&mut self, error: Error) -> Result<()> {
		self.current_status = error.0;
		Err(error)
	}

	/// Ends the message being built, if any, and starts one with `code`.
	/// `min_size` is the room its attachments will need.
	pub fn start_message(&mut self, code: i32, min_size: usize) -> Result<()> {
		if self.end_message(false).is_err() {
			self.cancel_message();
		}

		let mut min_size = min_size;
		if min_size > MAX_BUFFER_SIZE - HEADER_SIZE {
			// Attach() sends it through an area.
			min_size = core::mem::size_of::<libroot_sys::area_id>();
		}
		min_size += HEADER_SIZE;

		// Not the buffer's real size, so that flushes come no later.
		if !self.buffer.is_empty()
			&& (min_size > self.space_left() || self.current_start >= WATERMARK)
		{
			self.flush(None, false)?;
		}

		if min_size > self.buffer.len() && self.adjust_buffer(min_size, false).is_err() {
			return self.fail(Error::NO_MEMORY);
		}

		let start = self.current_start;
		let header = &mut self.buffer[start..start + HEADER_SIZE];
		header[0..4].copy_from_slice(&0i32.to_ne_bytes());
		header[4..8].copy_from_slice(&(code as u32).to_ne_bytes());
		header[8..12].copy_from_slice(&0u32.to_ne_bytes());

		self.current_end += HEADER_SIZE;
		Ok(())
	}

	/// Finishes the message being built; it is sent with the next flush.
	pub fn end_message(&mut self, needs_reply: bool) -> Result<()> {
		if self.current_end == self.current_start || self.current_status < libroot_sys::B_OK {
			return self.status();
		}

		let start = self.current_start;
		let size = self.current_message_size() as i32;
		self.buffer[start..start + 4].copy_from_slice(&size.to_ne_bytes());
		if needs_reply {
			let mut flags = [0u8; 4];
			flags.copy_from_slice(&self.buffer[start + 8..start + 12]);
			let flags = u32::from_ne_bytes(flags) | NEEDS_REPLY;
			self.buffer[start + 8..start + 12].copy_from_slice(&flags.to_ne_bytes());
		}

		self.current_start = self.current_end;
		Ok(())
	}

	/// Drops the message being built and clears an earlier error.
	pub fn cancel_message(&mut self) {
		self.current_end = self.current_start;
		self.current_status = libroot_sys::B_OK;
		self.pending_caps.clear();
	}

	/// Appends raw bytes to the message being built.
	pub fn attach_bytes(&mut self, data: &[u8]) -> Result<()> {
		self.status()?;
		if data.is_empty() {
			return self.fail(Error::BAD_VALUE);
		}
		if self.current_end == self.current_start {
			// start_message() first
			return Err(Error::NO_INIT);
		}

		let use_area = data.len() >= MAX_BUFFER_SIZE;
		let size = if use_area {
			core::mem::size_of::<libroot_sys::area_id>()
		} else {
			data.len()
		};

		if self.space_left() < size {
			if let Err(error) = self.flush_completed(size + self.current_message_size()) {
				return self.fail(error);
			}
		}

		if use_area {
			if self.target_team < 0 {
				match self.kernel.port_team(self.port) {
					Ok(team) => self.target_team = team,
					Err(error) => return self.fail(error),
				}
			}
			// The C++ code rounds up a whole page past the size.
			let aligned = (data.len() + PAGE_SIZE) & !(PAGE_SIZE - 1);
			let area = match self.kernel.send_area(data, aligned, self.target_team) {
				Ok(area) => area,
				Err(error) => return self.fail(error),
			};
			self.put(&area.to_ne_bytes());
		} else {
			self.put(data);
		}
		Ok(())
	}

	fn put(&mut self, data: &[u8]) {
		let end = self.current_end;
		self.buffer[end..end + data.len()].copy_from_slice(data);
		self.current_end += data.len();
	}

	/// Appends a plain value as its bytes.
	pub fn attach<T: ToWire>(&mut self, value: &T) -> Result<()> {
		let mut bytes = [0u8; 64];
		let size = core::mem::size_of::<T>();
		if size <= bytes.len() {
			value.write_wire(&mut bytes[..size]);
			self.attach_bytes(&bytes[..size])
		} else {
			let mut bytes = vec![0u8; size];
			value.write_wire(&mut bytes);
			self.attach_bytes(&bytes)
		}
	}

	/// Appends a slice of plain values, as one attachment.
	pub fn attach_slice<T: ToWire>(&mut self, values: &[T]) -> Result<()> {
		let size = core::mem::size_of::<T>();
		let mut bytes = vec![0u8; std::mem::size_of_val(values)];
		for (value, out) in values.iter().zip(bytes.chunks_exact_mut(size)) {
			value.write_wire(out);
		}
		self.attach_bytes(&bytes)
	}

	/// `AttachString()`: an `int32` length, then the bytes, no terminator.
	/// The string ends at its first NUL, as `strlen()` would have it;
	/// `max_length` is the C++ `length` argument (`None` for -1). A string
	/// longer than 4096 bytes with no `max_length` is sent empty, as libbe
	/// does.
	pub fn attach_string(&mut self, string: &[u8], max_length: Option<usize>) -> Result<()> {
		let max = string.iter().position(|&b| b == 0).unwrap_or(string.len());
		let length = match max_length {
			None if max > MAX_STRING_SIZE => 0,
			None => max,
			Some(length) => length.min(max),
		};

		self.attach(&(length as i32))?;
		if length > 0 {
			if let Err(error) = self.attach_bytes(&string[..length]) {
				// rewind the transaction
				self.current_end -= core::mem::size_of::<i32>();
				return Err(error);
			}
		}
		Ok(())
	}

	/// `AttachRegion()`.
	pub fn attach_region(&mut self, region: &Region) -> Result<()> {
		// Like the C++ code, only the last attach's result is returned.
		let _ = self.attach(&(region.rects.len() as i32));
		if !region.rects.is_empty() {
			let _ = self.attach(&region.bounds);
			return self.attach_slice(&region.rects);
		}
		self.attach(&region.bounds)
	}

	/// `AttachShape()`.
	pub fn attach_shape(&mut self, shape: &Shape) -> Result<()> {
		let _ = self.attach(&(shape.ops.len() as i32));
		let _ = self.attach(&(shape.points.len() as i32));
		if !shape.ops.is_empty() {
			let _ = self.attach_slice(&shape.ops);
		}
		if !shape.points.is_empty() {
			let _ = self.attach_slice(&shape.points);
		}
		Ok(())
	}

	/// `AttachGradient()`.
	pub fn attach_gradient(&mut self, gradient: &Gradient) -> Result<()> {
		let _ = self.attach(&gradient.kind.type_code());
		let _ = self.attach(&(gradient.stops.len() as i32));
		for &(color, offset) in &gradient.stops {
			let _ = self.attach(&be_proto::wire::BGradient_ColorStop { color, offset });
		}
		match gradient.kind {
			GradientKind::Linear { start, end } => {
				let _ = self.attach(&start);
				let _ = self.attach(&end);
			}
			GradientKind::Radial { center, radius } => {
				let _ = self.attach(&center);
				let _ = self.attach(&radius);
			}
			GradientKind::RadialFocus {
				center,
				focal,
				radius,
			} => {
				let _ = self.attach(&center);
				let _ = self.attach(&focal);
				let _ = self.attach(&radius);
			}
			GradientKind::Diamond { center } => {
				let _ = self.attach(&center);
			}
			GradientKind::Conic { center, angle } => {
				let _ = self.attach(&center);
				let _ = self.attach(&angle);
			}
			GradientKind::None => {}
		}
		Ok(())
	}

	/// `AttachAffineTransform()`.
	pub fn attach_affine_transform(&mut self, transform: &AffineTransform) -> Result<()> {
		self.attach(transform)
	}

	/// Queues a vref cap for the next flush, which then goes through
	/// `write_port_with_caps()`.
	pub fn attach_vref_cap(&mut self, cap: port_cap_in) {
		self.pending_caps.push(cap);
	}

	pub fn attach_vref_caps(&mut self, caps: &[port_cap_in]) {
		self.pending_caps.extend_from_slice(caps);
	}

	pub fn has_vref_caps(&self) -> bool {
		!self.pending_caps.is_empty()
	}

	fn adjust_buffer(&mut self, new_size: usize, keep_old: bool) -> Result<Option<Vec<u8>>> {
		let new_size = if new_size <= INITIAL_BUFFER_SIZE {
			INITIAL_BUFFER_SIZE
		} else if new_size > MAX_BUFFER_SIZE {
			return Err(Error::BUFFER_OVERFLOW);
		} else {
			(new_size + PAGE_SIZE - 1) & !(PAGE_SIZE - 1)
		};

		if new_size == self.buffer.len() {
			return Ok(None);
		}

		let old = core::mem::replace(&mut self.buffer, vec![0u8; new_size]);
		Ok(if keep_old { Some(old) } else { None })
	}

	/// Flushes the finished messages and moves the unfinished one to the
	/// front of a buffer of `new_size`.
	fn flush_completed(&mut self, new_size: usize) -> Result<()> {
		// hide the unfinished message from flush()
		let end = self.current_end;
		let start = self.current_start;
		self.current_end = self.current_start;

		if let Err(error) = self.flush(None, false) {
			self.current_end = end;
			return Err(error);
		}

		let old = self.adjust_buffer(new_size, true)?;

		self.current_end = end - start;
		match old {
			Some(old) => self.buffer[..self.current_end].copy_from_slice(&old[start..end]),
			None => self.buffer.copy_within(start..end, 0),
		}
		Ok(())
	}

	/// Ends the message being built and writes every finished one to the
	/// port in one port message. `timeout` is relative; `None` waits.
	pub fn flush(&mut self, timeout: Option<bigtime_t>, needs_reply: bool) -> Result<()> {
		self.status()?;

		let _ = self.end_message(needs_reply);
		if self.current_start == 0 {
			return Ok(());
		}

		let timeout = timeout.filter(|&t| t != be_kernel::INFINITE_TIMEOUT);
		let error = self.kernel.write_port(
			self.port,
			LINK_CODE,
			&self.buffer[..self.current_end],
			&self.pending_caps,
			timeout,
		);
		// The caps belong to this write only, whether it worked or not.
		self.pending_caps.clear();
		be_kernel::status(error)?;

		self.current_end = 0;
		self.current_start = 0;
		Ok(())
	}

	/// The error that stops this sender, as a `status_t` (`B_OK` if none).
	pub fn current_status(&self) -> status_t {
		code_of(self.status())
	}
}
