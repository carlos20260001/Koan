//! Plain values that go on the wire as their in-memory bytes, the way the
//! C++ side does `Attach(&value, sizeof(value))` and `Read(&value)`.

use be_proto::wire as proto;

/// A `repr(C)` value whose bytes are what libbe sends for it.
///
/// # Safety
/// `write_wire` must initialise all of `out`. The default copies the value's
/// bytes, so a type using it must have no padding and no pointers; a type
/// with trailing padding (the structs ending in a `bool`) overrides it.
pub unsafe trait ToWire: Copy {
	fn write_wire(&self, out: &mut [u8]) {
		debug_assert_eq!(out.len(), core::mem::size_of::<Self>());
		// SAFETY: the trait's contract: no padding, so every byte is
		// initialised.
		unsafe {
			core::ptr::copy_nonoverlapping(
				self as *const Self as *const u8,
				out.as_mut_ptr(),
				out.len(),
			);
		}
	}
}

/// A value that can be rebuilt from any bytes a client sends.
///
/// Types where every bit pattern is valid get the plain copy; those with a
/// `bool` fix it up first, since a client may send any byte there.
pub trait FromWire: ToWire + Default {
	fn from_wire(bytes: &[u8]) -> Self {
		debug_assert_eq!(bytes.len(), core::mem::size_of::<Self>());
		let mut value = Self::default();
		// SAFETY: implemented (below) only for types where every bit
		// pattern is valid, or after the bool bytes have been normalised.
		unsafe {
			core::ptr::copy_nonoverlapping(
				bytes.as_ptr(),
				&mut value as *mut Self as *mut u8,
				bytes.len(),
			);
		}
		value
	}
}

macro_rules! plain {
	($($t:ty),* $(,)?) => {$(
		unsafe impl ToWire for $t {}
		impl FromWire for $t {}
	)*};
}

plain!(
	i8,
	u8,
	i16,
	u16,
	i32,
	u32,
	i64,
	u64,
	f32,
	f64,
	[f64; 6],
	proto::BPoint,
	proto::BRect,
	proto::rgb_color,
	proto::pattern,
	proto::clipping_rect,
	proto::BGradient_ColorStop,
	proto::escapement_delta,
	proto::ViewDragImageInfo,
	proto::ViewBeginRectTrackingInfo,
	proto::ViewSetLineModeInfo,
	proto::ViewBlendingModeInfo,
	proto::ViewDrawBitmapInfo,
	proto::ViewDrawStringInfo,
	proto::ViewStrokeLineInfo,
	proto::ViewLineArrayInfo,
	proto::ViewFrameLineArrayInfo,
);

unsafe impl ToWire for bool {}

impl FromWire for bool {
	fn from_wire(bytes: &[u8]) -> Self {
		bytes[0] != 0
	}
}

/// Structs with `bool` members: any non-zero byte reads as `true`, which is
/// what C++ does with them.
macro_rules! with_bools {
	($t:ty, $($field:ident).+) => {
		unsafe impl ToWire for $t {
			fn write_wire(&self, out: &mut [u8]) {
				// The bool is the last member: everything after it is
				// padding, sent as zeroes.
				let end = core::mem::offset_of!($t, $($field).+) + 1;
				// SAFETY: bytes before the bool's end are members, all
				// initialised; there is no interior padding (checked
				// against the C++ layout in be-link-compat).
				unsafe {
					core::ptr::copy_nonoverlapping(
						self as *const Self as *const u8,
						out.as_mut_ptr(),
						end,
					);
				}
				out[end..].fill(0);
			}
		}
		impl FromWire for $t {
			fn from_wire(bytes: &[u8]) -> Self {
				let mut copy = [0u8; core::mem::size_of::<$t>()];
				copy.copy_from_slice(bytes);
				let offset = core::mem::offset_of!($t, $($field).+);
				copy[offset] = (copy[offset] != 0) as u8;
				let mut value = Self::default();
				// SAFETY: the bool byte is now 0 or 1; every other member
				// accepts any bit pattern.
				unsafe {
					core::ptr::copy_nonoverlapping(
						copy.as_ptr(),
						&mut value as *mut Self as *mut u8,
						copy.len(),
					);
				}
				value
			}
		}
	};
}

with_bools!(proto::ViewSetStateInfo, fontAntialiasing);
with_bools!(proto::ViewGetStateInfo, viewStateInfo.fontAntialiasing);
with_bools!(proto::ViewSetViewCursorInfo, sync);
