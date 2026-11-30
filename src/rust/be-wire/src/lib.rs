//! Values that go on the wire as their bytes, the way the C++ code does
//! `Attach(&value, sizeof(value))` and `Read(&value)`: [`ToWire`] and
//! [`FromWire`] for the plain types and the protocol structs; and shape and
//! gradient data as the link bindings pass it.
//!
//! No C++ source corresponds to this crate.

mod shapes;
mod wire;

pub use shapes::{AffineTransform, Gradient, GradientKind, RawGradient, RawStop, Shape};

pub use wire::{FromWire, ToWire};

pub use be_proto::wire::{clipping_rect, rgb_color, BPoint, BRect};
