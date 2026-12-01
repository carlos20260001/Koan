//! app_server's `DrawState` (src/servers/app/DrawState.cpp) in Rust: a
//! view's drawing state, as `AS_VIEW_SET_STATE` sends it.
//!
//! A port, begun: the state's values, their defaults and `ReadFromLink()`.
//! The state stack (`PushState()`), UI-color tints, the combined origin,
//! scale and transform of nested states, and alpha masks come later.

use be_link_receiver::LinkReceiver;
use be_proto::wire as proto;
use be_region::Region;
use be_status::Result;
use be_wire::{rgb_color, BPoint};

/// `B_DEFAULT_MITER_LIMIT`.
pub const DEFAULT_MITER_LIMIT: f32 = 10.0;
/// `B_NONZERO` (fill rule).
pub const NONZERO: i32 = 1;
/// `B_SOLID_HIGH`, the pattern of plain drawing.
pub const SOLID_HIGH: [u8; 8] = [0xff; 8];

#[derive(Debug, Clone)]
pub struct DrawState {
	pub pen_location: BPoint,
	pub pen_size: f32,
	pub high_color: rgb_color,
	pub low_color: rgb_color,
	pub pattern: [u8; 8],
	pub drawing_mode: u32,
	pub origin: BPoint,
	pub scale: f32,
	pub line_join: u32,
	pub line_cap: u32,
	pub miter_limit: f32,
	pub fill_rule: i32,
	pub alpha_source: u32,
	pub alpha_function: u32,
	pub font_aliasing: bool,
	/// The view's transform: sx, shy, shx, sy, tx, ty.
	pub transform: [f64; 6],
	/// The view's own clipping (`ConstrainClippingRegion()`), in view
	/// coordinates; `None` for none.
	pub clipping: Option<Region>,
}

impl Default for DrawState {
	/// `DrawState()`.
	fn default() -> Self {
		DrawState {
			pen_location: BPoint { x: 0.0, y: 0.0 },
			pen_size: 1.0,
			high_color: rgb_color {
				red: 0,
				green: 0,
				blue: 0,
				alpha: 255,
			},
			low_color: rgb_color {
				red: 255,
				green: 255,
				blue: 255,
				alpha: 255,
			},
			pattern: SOLID_HIGH,
			drawing_mode: proto::drawing_mode_B_OP_COPY,
			origin: BPoint { x: 0.0, y: 0.0 },
			scale: 1.0,
			line_join: proto::join_mode_B_MITER_JOIN,
			line_cap: proto::cap_mode_B_BUTT_CAP,
			miter_limit: DEFAULT_MITER_LIMIT,
			fill_rule: NONZERO,
			alpha_source: proto::source_alpha_B_PIXEL_ALPHA,
			alpha_function: proto::alpha_function_B_ALPHA_OVERLAY,
			font_aliasing: false,
			transform: [1.0, 0.0, 0.0, 1.0, 0.0, 0.0],
			clipping: None,
		}
	}
}

impl DrawState {
	/// `ReadFromLink()`: `ViewSetStateInfo`, the transform, and the
	/// clipping region if there is one.
	pub fn read_from_link(&mut self, link: &mut LinkReceiver) -> Result<()> {
		let info: proto::ViewSetStateInfo = link.read()?;
		let transform: [f64; 6] = link.read()?;
		let has_clipping: bool = link.read()?;
		let clipping = if has_clipping {
			Some(link.read_region()?)
		} else {
			None
		};

		self.pen_location = info.penLocation;
		self.pen_size = info.penSize;
		self.high_color = info.highColor;
		self.low_color = info.lowColor;
		self.pattern = info.pattern.data;
		self.drawing_mode = info.drawingMode;
		self.origin = info.origin;
		self.scale = info.scale;
		self.line_join = info.lineJoin;
		self.line_cap = info.lineCap;
		self.miter_limit = info.miterLimit;
		self.fill_rule = info.fillRule;
		self.alpha_source = info.alphaSourceMode;
		self.alpha_function = info.alphaFunctionMode;
		self.font_aliasing = info.fontAntialiasing;
		self.transform = transform;
		self.clipping = clipping;
		Ok(())
	}
}
