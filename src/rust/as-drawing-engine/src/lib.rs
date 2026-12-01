//! Bindings to app_server's `DrawingEngine`
//! (src/servers/app/drawing/DrawingEngine.cpp): what app_server draws with,
//! Painter and AGG underneath. Every call goes to app_server's code, so
//! pixels come out as the C++ server's do.
//!
//! A [`DrawingEngine`] is borrowed from the binding of the subclass that
//! owns it (as-bitmap-drawing-engine for off-screen drawing).
//!
//! `BRect` and `BPoint` cross to C++ by pointer: their user-defined copy
//! constructors make the C++ ABI pass them by hidden reference.

use as_server_font::ServerFont;
use be_region::Region;
use be_wire::{rgb_color, AffineTransform, BPoint, BRect, Gradient, RawGradient, RawStop, Shape};
use core::ffi::{c_char, c_void};
use core::marker::PhantomData;

type Raw = *mut c_void;

extern "C" {
	fn as_drawing_engine_lock_parallel(e: Raw) -> bool;
	fn as_drawing_engine_unlock_parallel(e: Raw);
	fn as_drawing_engine_lock_exclusive(e: Raw) -> bool;
	fn as_drawing_engine_unlock_exclusive(e: Raw);
	fn as_drawing_engine_constrain_clipping(e: Raw, region: Raw);
	fn as_drawing_engine_set_high_color(e: Raw, c: rgb_color);
	fn as_drawing_engine_set_low_color(e: Raw, c: rgb_color);
	fn as_drawing_engine_set_pen_size(e: Raw, size: f32);
	fn as_drawing_engine_set_stroke_mode(e: Raw, cap: i32, join: i32, miter: f32);
	fn as_drawing_engine_set_fill_rule(e: Raw, rule: i32);
	fn as_drawing_engine_set_pattern(e: Raw, data: *const u8);
	fn as_drawing_engine_set_drawing_mode(e: Raw, mode: i32);
	fn as_drawing_engine_set_blending_mode(e: Raw, source: i32, function: i32);
	fn as_drawing_engine_set_font(e: Raw, font: Raw);
	fn as_drawing_engine_set_transform(e: Raw, m: *const f64, x: i32, y: i32);
	fn as_drawing_engine_invert_rect(e: Raw, r: *const BRect);
	fn as_drawing_engine_fill_rect_color(e: Raw, r: *const BRect, c: rgb_color);
	fn as_drawing_engine_fill_rect(e: Raw, r: *const BRect);
	fn as_drawing_engine_stroke_rect_color(e: Raw, r: *const BRect, c: rgb_color);
	fn as_drawing_engine_stroke_rect(e: Raw, r: *const BRect);
	fn as_drawing_engine_fill_region_color(e: Raw, region: Raw, c: rgb_color);
	fn as_drawing_engine_fill_region(e: Raw, region: Raw);
	fn as_drawing_engine_stroke_line_color(
		e: Raw,
		a: *const BPoint,
		b: *const BPoint,
		c: rgb_color,
	);
	fn as_drawing_engine_stroke_line(e: Raw, a: *const BPoint, b: *const BPoint);
	fn as_drawing_engine_stroke_point(e: Raw, p: *const BPoint, c: rgb_color);
	fn as_drawing_engine_draw_ellipse(e: Raw, r: *const BRect, filled: bool);
	fn as_drawing_engine_draw_arc(e: Raw, r: *const BRect, angle: f32, span: f32, filled: bool);
	fn as_drawing_engine_draw_round_rect(e: Raw, r: *const BRect, xr: f32, yr: f32, filled: bool);
	fn as_drawing_engine_draw_bezier(e: Raw, points: *mut BPoint, filled: bool);
	fn as_drawing_engine_draw_polygon(
		e: Raw,
		points: *mut BPoint,
		count: i32,
		bounds: *const BRect,
		filled: bool,
		closed: bool,
	);
	fn as_drawing_engine_draw_triangle(
		e: Raw,
		points: *mut BPoint,
		bounds: *const BRect,
		filled: bool,
	);
	fn as_drawing_engine_draw_shape(
		e: Raw,
		bounds: *const BRect,
		op_count: i32,
		ops: *const u32,
		point_count: i32,
		points: *const BPoint,
		filled: bool,
		offset: *const BPoint,
		scale: f32,
	);
	fn as_drawing_engine_fill_rect_gradient(e: Raw, r: *const BRect, g: *const RawGradient);
	fn as_drawing_engine_draw_ellipse_gradient(
		e: Raw,
		r: *const BRect,
		filled: bool,
		g: *const RawGradient,
	);
	fn as_drawing_engine_draw_string(
		e: Raw,
		s: *const c_char,
		length: i32,
		at: *const BPoint,
		end: *mut BPoint,
	);
	fn as_drawing_engine_string_width(e: Raw, s: *const c_char, length: i32) -> f32;
	fn as_drawing_engine_copy_region(e: Raw, region: Raw, x: i32, y: i32) -> bool;
}

/// `drawing_mode`.
pub mod mode {
	pub const COPY: i32 = 0;
	pub const OVER: i32 = 1;
	pub const ERASE: i32 = 2;
	pub const INVERT: i32 = 3;
	pub const ADD: i32 = 4;
	pub const SUBTRACT: i32 = 5;
	pub const BLEND: i32 = 6;
	pub const MIN: i32 = 7;
	pub const MAX: i32 = 8;
	pub const SELECT: i32 = 9;
	pub const ALPHA: i32 = 10;
}

/// `B_SOLID_HIGH`, the pattern of plain drawing.
pub const SOLID_HIGH: [u8; 8] = [0xff; 8];

/// A `DrawingEngine` owned by something else, for as long as it is borrowed.
pub struct DrawingEngine<'a> {
	raw: Raw,
	_owner: PhantomData<&'a mut ()>,
}

fn with_gradient<R>(gradient: &Gradient, f: impl FnOnce(&RawGradient) -> R) -> R {
	let stops: Vec<RawStop> = gradient
		.stops
		.iter()
		.map(|&(color, offset)| RawStop { color, offset })
		.collect();
	let (kind, params) = gradient.kind.to_raw();
	f(&RawGradient {
		kind,
		stop_count: stops.len() as i32,
		stops: stops.as_ptr(),
		params,
	})
}

impl<'a> DrawingEngine<'a> {
	/// # Safety
	/// `raw` is a valid `DrawingEngine*` that outlives `'a` and is used
	/// only through this value meanwhile.
	pub unsafe fn from_raw(raw: *mut c_void) -> Self {
		DrawingEngine {
			raw,
			_owner: PhantomData,
		}
	}

	/// `LockParallelAccess()`: drawing calls are made with it held.
	pub fn lock_parallel(&mut self) -> bool {
		unsafe { as_drawing_engine_lock_parallel(self.raw) }
	}

	pub fn unlock_parallel(&mut self) {
		unsafe { as_drawing_engine_unlock_parallel(self.raw) }
	}

	/// `LockExclusiveAccess()`: for copying and frame buffer changes.
	pub fn lock_exclusive(&mut self) -> bool {
		unsafe { as_drawing_engine_lock_exclusive(self.raw) }
	}

	pub fn unlock_exclusive(&mut self) {
		unsafe { as_drawing_engine_unlock_exclusive(self.raw) }
	}

	/// `ConstrainClippingRegion()`: drawing stays inside `region`.
	pub fn constrain_clipping(&mut self, region: &Region) {
		unsafe { as_drawing_engine_constrain_clipping(self.raw, region.as_raw()) }
	}

	pub fn set_high_color(&mut self, color: rgb_color) {
		unsafe { as_drawing_engine_set_high_color(self.raw, color) }
	}

	pub fn set_low_color(&mut self, color: rgb_color) {
		unsafe { as_drawing_engine_set_low_color(self.raw, color) }
	}

	pub fn set_pen_size(&mut self, size: f32) {
		unsafe { as_drawing_engine_set_pen_size(self.raw, size) }
	}

	/// `SetStrokeMode()`: `cap_mode`, `join_mode`, miter limit.
	pub fn set_stroke_mode(&mut self, cap: i32, join: i32, miter_limit: f32) {
		unsafe { as_drawing_engine_set_stroke_mode(self.raw, cap, join, miter_limit) }
	}

	pub fn set_fill_rule(&mut self, rule: i32) {
		unsafe { as_drawing_engine_set_fill_rule(self.raw, rule) }
	}

	pub fn set_pattern(&mut self, pattern: [u8; 8]) {
		unsafe { as_drawing_engine_set_pattern(self.raw, pattern.as_ptr()) }
	}

	/// `SetDrawingMode()`: one of [`mode`].
	pub fn set_drawing_mode(&mut self, mode: i32) {
		unsafe { as_drawing_engine_set_drawing_mode(self.raw, mode) }
	}

	/// `SetBlendingMode()`: `source_alpha`, `alpha_function`.
	pub fn set_blending_mode(&mut self, source: i32, function: i32) {
		unsafe { as_drawing_engine_set_blending_mode(self.raw, source, function) }
	}

	pub fn set_font(&mut self, font: &ServerFont) {
		unsafe { as_drawing_engine_set_font(self.raw, font.as_raw()) }
	}

	/// `SetTransform()`, with the device offset.
	pub fn set_transform(&mut self, transform: &AffineTransform, x_offset: i32, y_offset: i32) {
		unsafe { as_drawing_engine_set_transform(self.raw, transform.as_ptr(), x_offset, y_offset) }
	}

	pub fn invert_rect(&mut self, rect: BRect) {
		unsafe { as_drawing_engine_invert_rect(self.raw, &rect) }
	}

	/// `FillRect(rect, color)`.
	pub fn fill_rect_color(&mut self, rect: BRect, color: rgb_color) {
		unsafe { as_drawing_engine_fill_rect_color(self.raw, &rect, color) }
	}

	/// `FillRect(rect)` with the current state.
	pub fn fill_rect(&mut self, rect: BRect) {
		unsafe { as_drawing_engine_fill_rect(self.raw, &rect) }
	}

	pub fn stroke_rect_color(&mut self, rect: BRect, color: rgb_color) {
		unsafe { as_drawing_engine_stroke_rect_color(self.raw, &rect, color) }
	}

	pub fn stroke_rect(&mut self, rect: BRect) {
		unsafe { as_drawing_engine_stroke_rect(self.raw, &rect) }
	}

	pub fn fill_region_color(&mut self, region: &Region, color: rgb_color) {
		unsafe { as_drawing_engine_fill_region_color(self.raw, region.as_raw(), color) }
	}

	pub fn fill_region(&mut self, region: &Region) {
		unsafe { as_drawing_engine_fill_region(self.raw, region.as_raw()) }
	}

	pub fn stroke_line_color(&mut self, start: BPoint, end: BPoint, color: rgb_color) {
		unsafe { as_drawing_engine_stroke_line_color(self.raw, &start, &end, color) }
	}

	pub fn stroke_line(&mut self, start: BPoint, end: BPoint) {
		unsafe { as_drawing_engine_stroke_line(self.raw, &start, &end) }
	}

	pub fn stroke_point(&mut self, point: BPoint, color: rgb_color) {
		unsafe { as_drawing_engine_stroke_point(self.raw, &point, color) }
	}

	pub fn draw_ellipse(&mut self, rect: BRect, filled: bool) {
		unsafe { as_drawing_engine_draw_ellipse(self.raw, &rect, filled) }
	}

	pub fn draw_arc(&mut self, rect: BRect, angle: f32, span: f32, filled: bool) {
		unsafe { as_drawing_engine_draw_arc(self.raw, &rect, angle, span, filled) }
	}

	pub fn draw_round_rect(&mut self, rect: BRect, x_radius: f32, y_radius: f32, filled: bool) {
		unsafe { as_drawing_engine_draw_round_rect(self.raw, &rect, x_radius, y_radius, filled) }
	}

	pub fn draw_bezier(&mut self, mut points: [BPoint; 4], filled: bool) {
		unsafe { as_drawing_engine_draw_bezier(self.raw, points.as_mut_ptr(), filled) }
	}

	pub fn draw_polygon(&mut self, points: &[BPoint], bounds: BRect, filled: bool, closed: bool) {
		let mut points = points.to_vec();
		unsafe {
			as_drawing_engine_draw_polygon(
				self.raw,
				points.as_mut_ptr(),
				points.len() as i32,
				&bounds,
				filled,
				closed,
			)
		}
	}

	pub fn draw_triangle(&mut self, mut points: [BPoint; 3], bounds: BRect, filled: bool) {
		unsafe { as_drawing_engine_draw_triangle(self.raw, points.as_mut_ptr(), &bounds, filled) }
	}

	/// `DrawShape()` of a shape's ops and points, placed at `offset` and
	/// scaled by `scale` as a view's are.
	pub fn draw_shape(
		&mut self,
		bounds: BRect,
		shape: &Shape,
		filled: bool,
		offset: BPoint,
		scale: f32,
	) {
		unsafe {
			as_drawing_engine_draw_shape(
				self.raw,
				&bounds,
				shape.ops.len() as i32,
				shape.ops.as_ptr(),
				shape.points.len() as i32,
				shape.points.as_ptr(),
				filled,
				&offset,
				scale,
			)
		}
	}

	pub fn fill_rect_gradient(&mut self, rect: BRect, gradient: &Gradient) {
		with_gradient(gradient, |g| unsafe {
			as_drawing_engine_fill_rect_gradient(self.raw, &rect, g)
		})
	}

	pub fn draw_ellipse_gradient(&mut self, rect: BRect, filled: bool, gradient: &Gradient) {
		with_gradient(gradient, |g| unsafe {
			as_drawing_engine_draw_ellipse_gradient(self.raw, &rect, filled, g)
		})
	}

	/// `DrawString()` of UTF-8 `text` with its baseline starting at `at`,
	/// in the current font; returns where the next glyph would go.
	pub fn draw_string(&mut self, text: &str, at: BPoint) -> BPoint {
		let mut end = BPoint::default();
		unsafe {
			as_drawing_engine_draw_string(
				self.raw,
				text.as_ptr().cast(),
				text.len() as i32,
				&at,
				&mut end,
			)
		};
		end
	}

	/// `StringWidth()` in the current font.
	pub fn string_width(&mut self, text: &str) -> f32 {
		unsafe { as_drawing_engine_string_width(self.raw, text.as_ptr().cast(), text.len() as i32) }
	}

	/// `CopyRegion()`: moves the pixels of `region` by the offset.
	pub fn copy_region(&mut self, region: &mut Region, x_offset: i32, y_offset: i32) -> bool {
		unsafe { as_drawing_engine_copy_region(self.raw, region.as_raw(), x_offset, y_offset) }
	}
}
