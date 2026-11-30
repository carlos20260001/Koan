//! Bindings to libbe's `BPrivate::LinkReceiver`
//! (src/kits/app/LinkReceiver.cpp): app_server's link protocol, receiving
//! side. Every call goes to libbe.

use be_region::Region;
use be_status::{check, Result, INFINITE_TIMEOUT};
use be_wire::BPoint;
use be_wire::{AffineTransform, FromWire, Gradient, GradientKind, RawStop, Shape};
use core::ffi::{c_char, c_void};
use libroot_sys::{bigtime_t, port_cap_out, port_id, status_t};

type Raw = *mut c_void;

#[repr(C)]
struct GradientOut {
	kind: i32,
	stop_count: i32,
	stops: *mut RawStop,
	params: [f32; 5],
}

extern "C" {
	fn be_link_receiver_new(port: port_id) -> Raw;
	fn be_link_receiver_delete(r: Raw);
	fn be_link_receiver_free(p: *mut c_void);
	fn be_link_receiver_set_port(r: Raw, port: port_id);
	fn be_link_receiver_port(r: Raw) -> port_id;
	fn be_link_receiver_get_next_message(r: Raw, code: *mut i32, timeout: bigtime_t) -> status_t;
	fn be_link_receiver_has_messages(r: Raw) -> bool;
	fn be_link_receiver_needs_reply(r: Raw) -> bool;
	fn be_link_receiver_code(r: Raw) -> i32;
	fn be_link_receiver_read(r: Raw, data: *mut c_void, size: isize) -> status_t;
	fn be_link_receiver_read_string(
		r: Raw,
		string: *mut *mut c_char,
		length: *mut usize,
	) -> status_t;
	fn be_link_receiver_read_region(r: Raw, region: *mut c_void) -> status_t;
	fn be_link_receiver_read_shape(
		r: Raw,
		ops: *mut *mut u32,
		op_count: *mut i32,
		points: *mut *mut BPoint,
		point_count: *mut i32,
	) -> status_t;
	fn be_link_receiver_read_gradient(r: Raw, g: *mut GradientOut) -> status_t;
	fn be_link_receiver_read_affine_transform(r: Raw, matrix: *mut f64) -> status_t;
	fn be_link_receiver_set_cap_aware(r: Raw, aware: bool);
	fn be_link_receiver_take_vref_caps(r: Raw, caps: *mut *mut port_cap_out) -> usize;
}

/// Copies a malloc()ed C array and frees it.
unsafe fn take_array<T: Copy>(pointer: *mut T, count: usize) -> Vec<T> {
	if pointer.is_null() {
		return Vec::new();
	}
	let out = core::slice::from_raw_parts(pointer, count).to_vec();
	be_link_receiver_free(pointer.cast());
	out
}

/// An owned `LinkReceiver` reading from a port.
pub struct LinkReceiver(Raw);

// SAFETY: a LinkReceiver has no thread affinity.
unsafe impl Send for LinkReceiver {}

impl LinkReceiver {
	pub fn new(port: port_id) -> Self {
		let raw = unsafe { be_link_receiver_new(port) };
		assert!(!raw.is_null(), "out of memory");
		LinkReceiver(raw)
	}

	pub fn port(&self) -> port_id {
		unsafe { be_link_receiver_port(self.0) }
	}

	pub fn set_port(&mut self, port: port_id) {
		unsafe { be_link_receiver_set_port(self.0, port) }
	}

	/// `GetNextMessage()`: the next message's code. `timeout` is relative;
	/// `None` waits.
	pub fn get_next_message(&mut self, timeout: Option<bigtime_t>) -> Result<i32> {
		let mut code = 0;
		check(unsafe {
			be_link_receiver_get_next_message(
				self.0,
				&mut code,
				timeout.unwrap_or(INFINITE_TIMEOUT),
			)
		})?;
		Ok(code)
	}

	pub fn has_messages(&self) -> bool {
		unsafe { be_link_receiver_has_messages(self.0) }
	}

	pub fn needs_reply(&self) -> bool {
		unsafe { be_link_receiver_needs_reply(self.0) }
	}

	/// `Code()`: the current message's code, `B_ERROR` when there is none.
	pub fn code(&self) -> i32 {
		unsafe { be_link_receiver_code(self.0) }
	}

	/// `Read(data, size)`.
	pub fn read_bytes(&mut self, out: &mut [u8]) -> Result<()> {
		check(unsafe { be_link_receiver_read(self.0, out.as_mut_ptr().cast(), out.len() as isize) })
	}

	/// `Read<T>()`: a plain value.
	pub fn read<T: FromWire>(&mut self) -> Result<T> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		self.read_bytes(&mut bytes)?;
		Ok(T::from_wire(&bytes))
	}

	/// `ReadString()`: the string's bytes.
	pub fn read_string(&mut self) -> Result<Vec<u8>> {
		let mut string: *mut c_char = core::ptr::null_mut();
		let mut length = 0usize;
		check(unsafe { be_link_receiver_read_string(self.0, &mut string, &mut length) })?;
		Ok(unsafe { take_array(string.cast::<u8>(), length) })
	}

	/// `ReadRegion()`.
	pub fn read_region(&mut self) -> Result<Region> {
		let region = Region::new();
		check(unsafe { be_link_receiver_read_region(self.0, region.as_raw()) })?;
		Ok(region)
	}

	/// `ReadShape()`. libbe reports success whatever it read.
	pub fn read_shape(&mut self) -> Result<Shape> {
		let (mut ops, mut op_count) = (core::ptr::null_mut(), 0i32);
		let (mut points, mut point_count) = (core::ptr::null_mut(), 0i32);
		let status = unsafe {
			be_link_receiver_read_shape(
				self.0,
				&mut ops,
				&mut op_count,
				&mut points,
				&mut point_count,
			)
		};
		let shape = unsafe {
			Shape {
				ops: take_array(ops, op_count.max(0) as usize),
				points: take_array(points, point_count.max(0) as usize),
			}
		};
		check(status)?;
		Ok(shape)
	}

	/// `ReadGradient()`. libbe reports `B_ERROR` for a gradient of
	/// `TYPE_NONE`.
	pub fn read_gradient(&mut self) -> Result<Gradient> {
		let mut out = GradientOut {
			kind: 0,
			stop_count: 0,
			stops: core::ptr::null_mut(),
			params: [0.0; 5],
		};
		let status = unsafe { be_link_receiver_read_gradient(self.0, &mut out) };
		let stops = unsafe { take_array(out.stops, out.stop_count.max(0) as usize) };
		check(status)?;
		Ok(Gradient {
			stops: stops.into_iter().map(|s| (s.color, s.offset)).collect(),
			kind: GradientKind::from_raw(out.kind, out.params),
		})
	}

	/// `ReadAffineTransform()`.
	pub fn read_affine_transform(&mut self) -> Result<AffineTransform> {
		let mut matrix = [0f64; 6];
		check(unsafe { be_link_receiver_read_affine_transform(self.0, matrix.as_mut_ptr()) })?;
		Ok(matrix)
	}

	/// `SetCapAware()`.
	pub fn set_cap_aware(&mut self, aware: bool) {
		unsafe { be_link_receiver_set_cap_aware(self.0, aware) }
	}

	/// `TakeVRefCaps()`: the caps of the last port message read.
	pub fn take_vref_caps(&mut self) -> Vec<port_cap_out> {
		let mut caps = core::ptr::null_mut();
		let count = unsafe { be_link_receiver_take_vref_caps(self.0, &mut caps) };
		unsafe { take_array(caps, count) }
	}
}

impl Drop for LinkReceiver {
	fn drop(&mut self) {
		unsafe { be_link_receiver_delete(self.0) }
	}
}
