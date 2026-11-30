//! The composite values LinkSender and LinkReceiver have their own
//! encodings for: regions, shapes, gradients and affine transforms.

use be_proto::wire as proto;
use be_proto::wire::{clipping_rect, rgb_color, BPoint};

/// A `BRegion` as it goes on the wire: `int32 count`, the bounds, then
/// `count` rects (none when it is empty).
///
/// These are `BRegion`'s internal rects, sent as it stores them: their
/// `right` and `bottom` are exclusive, one past what `RectAtInt()` and
/// `FrameInt()` report, and an empty region's bounds are (0, 0, 0, 0). The
/// rects keep `BRegion`'s banded order; this type does no region
/// arithmetic.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Region {
	pub bounds: clipping_rect,
	pub rects: Vec<clipping_rect>,
}

impl Region {
	/// An empty region, as `BRegion` sends one.
	pub fn empty() -> Self {
		Region::default()
	}
}

/// A `BShape`'s data: its op list and its points.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Shape {
	pub ops: Vec<u32>,
	pub points: Vec<BPoint>,
}

/// One of `BGradient`'s types and the values it carries after the stops.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum GradientKind {
	Linear {
		start: BPoint,
		end: BPoint,
	},
	Radial {
		center: BPoint,
		radius: f32,
	},
	RadialFocus {
		center: BPoint,
		focal: BPoint,
		radius: f32,
	},
	Diamond {
		center: BPoint,
	},
	Conic {
		center: BPoint,
		angle: f32,
	},
	None,
}

impl GradientKind {
	pub fn type_code(&self) -> proto::BGradient_Type {
		match self {
			GradientKind::Linear { .. } => proto::BGradient_Type_TYPE_LINEAR,
			GradientKind::Radial { .. } => proto::BGradient_Type_TYPE_RADIAL,
			GradientKind::RadialFocus { .. } => proto::BGradient_Type_TYPE_RADIAL_FOCUS,
			GradientKind::Diamond { .. } => proto::BGradient_Type_TYPE_DIAMOND,
			GradientKind::Conic { .. } => proto::BGradient_Type_TYPE_CONIC,
			GradientKind::None => proto::BGradient_Type_TYPE_NONE,
		}
	}
}

/// A `BGradient`: its color stops and its type.
#[derive(Debug, Clone, PartialEq)]
pub struct Gradient {
	pub stops: Vec<(rgb_color, f32)>,
	pub kind: GradientKind,
}

/// A `BAffineTransform`'s six matrix values, `sx, shy, shx, sy, tx, ty`,
/// in that order (the order of its members, sent from `&sx`).
pub type AffineTransform = [f64; 6];
