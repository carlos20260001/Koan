//! `BPrivate::LinkReceiver` (src/kits/app/LinkReceiver.cpp) in Rust.
//!
//! Reads one port message and hands out the link messages packed in it one
//! at a time; reads past the end of the current message fail and stay
//! failed until the next one, as in C++.

use be_kernel::PAGE_SIZE;
use be_kernel::{bigtime_t, port_cap_out, port_id, port_message_info, Error, Kernel, Result};
use be_proto::wire as proto;
use be_wire::{clipping_rect, BPoint};
use be_wire::{AffineTransform, FromWire, Gradient, GradientKind, Region, Shape};

const HEADER_SIZE: usize = core::mem::size_of::<be_proto::wire::message_header>();
const INITIAL_BUFFER_SIZE: usize = be_proto::wire::kInitialBufferSize;
const MAX_BUFFER_SIZE: usize = be_proto::wire::kMaxBufferSize;
const LINK_CODE: i32 = be_proto::wire::kLinkCode;
const NEEDS_REPLY: u32 = be_proto::wire::kNeedsReply;

/// Caps picked up per port read, as in C++.
const MAX_CAPS: usize = 16;

pub struct LinkReceiver<K: Kernel> {
	kernel: K,
	port: port_id,

	buffer: Vec<u8>,
	recv_position: usize,
	recv_start: usize,
	data_size: usize,
	reply_size: usize,

	read_error: Option<Error>,

	cap_aware: bool,
	received_caps: Vec<port_cap_out>,
	want_sender: bool,
	sender: Option<port_message_info>,
}

impl<K: Kernel> LinkReceiver<K> {
	pub fn new(kernel: K, port: port_id) -> Self {
		LinkReceiver {
			kernel,
			port,
			buffer: Vec::new(),
			recv_position: 0,
			recv_start: 0,
			data_size: 0,
			reply_size: 0,
			read_error: None,
			cap_aware: true,
			received_caps: Vec::new(),
			want_sender: false,
			sender: None,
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

	/// Whether port reads pick up caps (`read_port_with_caps`); on by
	/// default, as in C++.
	pub fn set_cap_aware(&mut self, aware: bool) {
		self.cap_aware = aware;
	}

	pub fn is_cap_aware(&self) -> bool {
		self.cap_aware
	}

	/// Also ask the kernel who sent each port message (needs cap-aware
	/// reads); see [`sender`](Self::sender). The C++ receiver has no such
	/// option; app_server uses it to know the client's team and uid.
	pub fn set_want_sender(&mut self, want: bool) {
		self.want_sender = want;
	}

	/// Who sent the port message the current link message came in.
	pub fn sender(&self) -> Option<&port_message_info> {
		self.sender.as_ref()
	}

	pub fn vref_cap_count(&self) -> usize {
		self.received_caps.len()
	}

	/// Hands over the caps that came with the last port message.
	pub fn take_vref_caps(&mut self) -> Vec<port_cap_out> {
		core::mem::take(&mut self.received_caps)
	}

	fn remaining(&self) -> isize {
		self.data_size as isize - (self.recv_start + self.reply_size) as isize
	}

	fn header_field(&self, offset: usize) -> u32 {
		let at = self.recv_start + offset;
		u32::from_ne_bytes(self.buffer[at..at + 4].try_into().unwrap())
	}

	/// Moves to the next link message, reading the port when the buffered
	/// ones are used up, and returns its code. `timeout` is relative;
	/// `None` waits.
	pub fn get_next_message(&mut self, timeout: Option<bigtime_t>) -> Result<i32> {
		self.read_error = None;
		let timeout = timeout.filter(|&t| t != be_kernel::INFINITE_TIMEOUT);

		let mut remaining = self.remaining();
		if remaining <= 0 {
			self.read_from_port(timeout)?;
			remaining = self.data_size as isize;
		} else {
			self.recv_start += self.reply_size;
			self.recv_position = self.recv_start;
		}

		if remaining < HEADER_SIZE as isize {
			self.reset_buffer();
			return Err(Error::ERROR);
		}

		let size = self.header_field(0) as i32;
		if size as isize > remaining || size < HEADER_SIZE as i32 {
			self.reset_buffer();
			return Err(Error::ERROR);
		}
		self.reply_size = size as usize;

		self.recv_position += HEADER_SIZE;
		Ok(self.header_field(4) as i32)
	}

	/// Whether a link message is buffered or the port has one waiting.
	pub fn has_messages(&self) -> bool {
		self.remaining() > 0 || self.kernel.port_count(self.port) > 0
	}

	pub fn needs_reply(&self) -> bool {
		self.reply_size != 0 && self.header_field(8) & NEEDS_REPLY != 0
	}

	/// The current message's code, `B_ERROR` when there is none.
	pub fn code(&self) -> i32 {
		if self.reply_size == 0 {
			return libroot_sys::B_ERROR;
		}
		self.header_field(4) as i32
	}

	fn reset_buffer(&mut self) {
		self.recv_position = 0;
		self.recv_start = 0;
		self.data_size = 0;
		self.reply_size = 0;
	}

	fn adjust_reply_buffer(&mut self, timeout: Option<bigtime_t>) -> Result<()> {
		let size = loop {
			let size = self.kernel.port_buffer_size(self.port, timeout);
			if size != libroot_sys::B_INTERRUPTED as isize {
				break size;
			}
		};
		if size < 0 {
			return Err(Error(size as i32));
		}

		let mut size = size as usize;
		if size > self.buffer.len() {
			if size <= INITIAL_BUFFER_SIZE {
				size = INITIAL_BUFFER_SIZE;
			} else {
				size = (size + PAGE_SIZE - 1) & !(PAGE_SIZE - 1);
			}
			if size > MAX_BUFFER_SIZE {
				return Err(Error::ERROR);
			}
			self.buffer = vec![0u8; size];
		}
		Ok(())
	}

	fn read_from_port(&mut self, timeout: Option<bigtime_t>) -> Result<()> {
		self.reset_buffer();
		self.adjust_reply_buffer(timeout)?;

		loop {
			let mut sender = port_message_info::default();
			let message = if self.cap_aware {
				let mut caps = [port_cap_out::default(); MAX_CAPS];
				let sender_out = if self.want_sender {
					Some(&mut sender)
				} else {
					None
				};
				let message = self.kernel.read_port(
					self.port,
					&mut self.buffer,
					Some(&mut caps),
					timeout,
					sender_out,
				)?;
				// Caps from an earlier message stay until new ones come.
				if message.cap_count > 0 {
					self.received_caps = caps[..message.cap_count].to_vec();
				}
				message
			} else {
				self.kernel
					.read_port(self.port, &mut self.buffer, None, timeout, None)?
			};

			// other messages are dropped without telling the caller
			if message.code != LINK_CODE {
				continue;
			}
			self.sender = self.want_sender.then_some(sender);
			self.data_size = message.size;
			return Ok(());
		}
	}

	fn fail(&mut self, error: Error) -> Result<()> {
		self.read_error = Some(error);
		Err(error)
	}

	/// Reads `out.len()` bytes of the current message. Sizes of
	/// `kMaxBufferSize` or more come out of an area, as the sender put them.
	pub fn read_bytes(&mut self, out: &mut [u8]) -> Result<()> {
		if let Some(error) = self.read_error {
			return Err(error);
		}
		if out.is_empty() {
			return self.fail(Error::BAD_VALUE);
		}
		if self.data_size == 0 || self.reply_size == 0 {
			// get_next_message() first
			return Err(Error::NO_INIT);
		}

		let use_area = out.len() >= MAX_BUFFER_SIZE;
		let size = if use_area {
			core::mem::size_of::<libroot_sys::area_id>()
		} else {
			out.len()
		};

		if self.recv_position + size > self.recv_start + self.reply_size {
			return self.fail(Error::BAD_VALUE);
		}

		let at = self.recv_position;
		if use_area {
			let area = i32::from_ne_bytes(self.buffer[at..at + 4].try_into().unwrap());
			if let Err(error) = self.kernel.receive_area(area, out) {
				self.read_error = Some(error);
			}
		} else {
			out.copy_from_slice(&self.buffer[at..at + size]);
		}
		self.recv_position += size;
		match self.read_error {
			Some(error) => Err(error),
			None => Ok(()),
		}
	}

	/// Reads a plain value.
	pub fn read<T: FromWire>(&mut self) -> Result<T> {
		let size = core::mem::size_of::<T>();
		let mut bytes = [0u8; 128];
		if size <= bytes.len() {
			self.read_bytes(&mut bytes[..size])?;
			Ok(T::from_wire(&bytes[..size]))
		} else {
			let mut bytes = vec![0u8; size];
			self.read_bytes(&mut bytes)?;
			Ok(T::from_wire(&bytes))
		}
	}

	/// Reads `count` plain values sent as one attachment.
	pub fn read_vec<T: FromWire>(&mut self, count: usize) -> Result<Vec<T>> {
		let size = core::mem::size_of::<T>();
		let bytes_needed = count.checked_mul(size).ok_or(Error::NO_MEMORY)?;
		// Don't allocate for a count the message cannot hold.
		if bytes_needed < MAX_BUFFER_SIZE
			&& self.recv_position + bytes_needed > self.recv_start + self.reply_size
		{
			self.fail(Error::BAD_VALUE)?;
		}
		let mut bytes = vec![0u8; bytes_needed];
		if count > 0 {
			self.read_bytes(&mut bytes)?;
		}
		Ok(bytes.chunks_exact(size).map(T::from_wire).collect())
	}

	fn rewind_length(&mut self) {
		self.recv_position -= core::mem::size_of::<i32>();
	}

	/// `ReadString()`: an `int32` length and that many bytes. A negative
	/// length fails with `B_ERROR` and leaves the length unread.
	pub fn read_string(&mut self) -> Result<Vec<u8>> {
		let length: i32 = self.read()?;
		if length < 0 {
			self.rewind_length();
			return Err(Error::ERROR);
		}
		let mut string = vec![0u8; length as usize];
		if length > 0 {
			// Like the char** variant: no rewind when the bytes fail.
			self.read_bytes(&mut string)?;
		}
		Ok(string)
	}

	/// `ReadString(char* buffer, size_t bufferSize)`: fails with
	/// `B_BUFFER_OVERFLOW` (length left unread) unless the string and its
	/// terminator fit in `buffer_size`.
	pub fn read_string_bounded(&mut self, buffer_size: usize) -> Result<Vec<u8>> {
		let length: i32 = self.read()?;
		if length >= 0 && length as usize >= buffer_size {
			self.rewind_length();
			return Err(Error::BUFFER_OVERFLOW);
		}
		if length < 0 {
			self.rewind_length();
			return Err(Error::ERROR);
		}
		let mut string = vec![0u8; length as usize];
		if length > 0 {
			if let Err(error) = self.read_bytes(&mut string) {
				self.rewind_length();
				return Err(error);
			}
		}
		Ok(string)
	}

	/// `ReadRegion()`. A negative count fails with `B_BAD_VALUE`; the C++
	/// one hands back a region with that count.
	pub fn read_region(&mut self) -> Result<Region> {
		let count: i32 = self.read()?;
		let bounds: clipping_rect = self.read()?;
		if count < 0 {
			self.fail(Error::BAD_VALUE)?;
		}
		let rects = if count > 0 {
			self.read_vec(count as usize)?
		} else {
			Vec::new()
		};
		Ok(Region { bounds, rects })
	}

	/// `ReadShape()`. The C++ one reports success whatever happened; this
	/// one returns the read error, if any.
	pub fn read_shape(&mut self) -> Result<Shape> {
		let op_count: i32 = self.read()?;
		let point_count: i32 = self.read()?;
		if op_count < 0 || point_count < 0 {
			self.fail(Error::BAD_VALUE)?;
		}
		let ops = self.read_vec::<u32>(op_count as usize)?;
		let points = self.read_vec::<BPoint>(point_count as usize)?;
		Ok(Shape { ops, points })
	}

	/// `ReadGradient()`.
	pub fn read_gradient(&mut self) -> Result<Gradient> {
		let kind: u32 = self.read()?;
		let count: i32 = self.read()?;
		if kind > proto::BGradient_Type_TYPE_NONE {
			// gradient_for_type() finds nothing
			return Err(Error::NO_MEMORY);
		}

		let mut stops = Vec::new();
		for _ in 0..count.max(0) {
			let stop: proto::BGradient_ColorStop = self.read()?;
			stops.push((stop.color, stop.offset));
		}

		let kind = match kind {
			proto::BGradient_Type_TYPE_LINEAR => GradientKind::Linear {
				start: self.read()?,
				end: self.read()?,
			},
			proto::BGradient_Type_TYPE_RADIAL => GradientKind::Radial {
				center: self.read()?,
				radius: self.read()?,
			},
			proto::BGradient_Type_TYPE_RADIAL_FOCUS => GradientKind::RadialFocus {
				center: self.read()?,
				focal: self.read()?,
				radius: self.read()?,
			},
			proto::BGradient_Type_TYPE_DIAMOND => GradientKind::Diamond {
				center: self.read()?,
			},
			proto::BGradient_Type_TYPE_CONIC => GradientKind::Conic {
				center: self.read()?,
				angle: self.read()?,
			},
			// The C++ one builds the BGradient but reports B_ERROR.
			_ => return Err(Error::ERROR),
		};
		Ok(Gradient { stops, kind })
	}

	/// `ReadAffineTransform()`.
	pub fn read_affine_transform(&mut self) -> Result<AffineTransform> {
		self.read()
	}

	/// Skips the rest of the current message.
	pub fn skip_message(&mut self) {
		self.recv_position = self.recv_start + self.reply_size;
	}
}
