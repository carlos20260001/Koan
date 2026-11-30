//! Values as libbe puts them on the wire.
//!
//! [`ToWire`]/[`FromWire`]: a `repr(C)` value goes out as its bytes, the way
//! the C++ code does `Attach(&value, sizeof(value))`. And the data of the
//! composite values the link protocol has its own encodings for: regions,
//! shapes, gradients and affine transforms (data only; the classes
//! themselves get crates of their own when they are ported).

mod types;
mod wire;

pub use types::{AffineTransform, Gradient, GradientKind, Region, Shape};
pub use wire::{FromWire, ToWire};

pub use be_proto::wire::{clipping_rect, rgb_color, BPoint, BRect};
