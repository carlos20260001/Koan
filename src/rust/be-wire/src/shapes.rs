//! Shape and gradient data as the link bindings pass them: what a
//! `BShape` or `BGradient` holds, without the class.

use be_proto::wire::{rgb_color, BPoint};

/// A `BShape`'s op list and points.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Shape {
	pub ops: Vec<u32>,
	pub points: Vec<BPoint>,
}

/// A `BGradient`'s type and the values that come after its stops.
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

/// A `BGradient`: its color stops (color, offset) and its kind.
#[derive(Debug, Clone, PartialEq)]
pub struct Gradient {
	pub stops: Vec<(rgb_color, f32)>,
	pub kind: GradientKind,
}

/// A `BAffineTransform`'s matrix: `sx, shy, shx, sy, tx, ty`.
pub type AffineTransform = [f64; 6];

/// The C form of a gradient the link shims exchange.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct RawGradient {
	pub kind: i32,
	pub stop_count: i32,
	pub stops: *const RawStop,
	pub params: [f32; 5],
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct RawStop {
	pub color: rgb_color,
	pub offset: f32,
}

impl GradientKind {
	/// `BGradient::Type` and the parameters, in the order the shims use.
	pub fn to_raw(&self) -> (i32, [f32; 5]) {
		match *self {
			GradientKind::Linear { start, end } => (0, [start.x, start.y, end.x, end.y, 0.0]),
			GradientKind::Radial { center, radius } => (1, [center.x, center.y, radius, 0.0, 0.0]),
			GradientKind::RadialFocus {
				center,
				focal,
				radius,
			} => (2, [center.x, center.y, focal.x, focal.y, radius]),
			GradientKind::Diamond { center } => (3, [center.x, center.y, 0.0, 0.0, 0.0]),
			GradientKind::Conic { center, angle } => (4, [center.x, center.y, angle, 0.0, 0.0]),
			GradientKind::None => (5, [0.0; 5]),
		}
	}

	pub fn from_raw(kind: i32, p: [f32; 5]) -> Self {
		let pt = |x, y| BPoint { x, y };
		match kind {
			0 => GradientKind::Linear {
				start: pt(p[0], p[1]),
				end: pt(p[2], p[3]),
			},
			1 => GradientKind::Radial {
				center: pt(p[0], p[1]),
				radius: p[2],
			},
			2 => GradientKind::RadialFocus {
				center: pt(p[0], p[1]),
				focal: pt(p[2], p[3]),
				radius: p[4],
			},
			3 => GradientKind::Diamond {
				center: pt(p[0], p[1]),
			},
			4 => GradientKind::Conic {
				center: pt(p[0], p[1]),
				angle: p[2],
			},
			_ => GradientKind::None,
		}
	}
}
