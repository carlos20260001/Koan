//! Bindings to libbe's `BRegion` (src/kits/interface/Region.cpp): the
//! region arithmetic app_server clips with, done by libbe itself.
//!
//! Rects are `clipping_rect`s with inclusive edges, as `RectAtInt()` and
//! `FrameInt()` give them.

use be_proto::wire::clipping_rect;
use core::ffi::c_void;

type Raw = *mut c_void;

extern "C" {
	fn be_region_new() -> Raw;
	fn be_region_clone(other: Raw) -> Raw;
	fn be_region_delete(r: Raw);
	fn be_region_assign(r: Raw, other: Raw);
	fn be_region_equals(r: Raw, other: Raw) -> bool;
	fn be_region_set(r: Raw, rect: clipping_rect);
	fn be_region_frame_int(r: Raw) -> clipping_rect;
	fn be_region_count_rects(r: Raw) -> i32;
	fn be_region_rect_at_int(r: Raw, index: i32) -> clipping_rect;
	fn be_region_intersects(r: Raw, rect: clipping_rect) -> bool;
	fn be_region_contains(r: Raw, x: i32, y: i32) -> bool;
	fn be_region_offset_by(r: Raw, x: i32, y: i32);
	fn be_region_scale_by(r: Raw, x: f32, y: f32);
	fn be_region_make_empty(r: Raw);
	fn be_region_include_rect(r: Raw, rect: clipping_rect);
	fn be_region_include(r: Raw, other: Raw);
	fn be_region_exclude_rect(r: Raw, rect: clipping_rect);
	fn be_region_exclude(r: Raw, other: Raw);
	fn be_region_intersect_with(r: Raw, other: Raw);
	fn be_region_exclusive_include(r: Raw, other: Raw);
}

/// An owned `BRegion`.
pub struct Region(Raw);

// SAFETY: a BRegion is plain data with no thread affinity; &self calls are
// const members.
unsafe impl Send for Region {}
unsafe impl Sync for Region {}

impl Region {
	/// An empty region.
	pub fn new() -> Self {
		let raw = unsafe { be_region_new() };
		assert!(!raw.is_null(), "out of memory");
		Region(raw)
	}

	/// A region of one rect.
	pub fn from_rect(rect: clipping_rect) -> Self {
		let mut region = Region::new();
		region.set(rect);
		region
	}

	/// The `BRegion*` for passing to other libbe bindings.
	pub fn as_raw(&self) -> *mut c_void {
		self.0
	}

	pub fn set(&mut self, rect: clipping_rect) {
		unsafe { be_region_set(self.0, rect) }
	}

	pub fn frame(&self) -> clipping_rect {
		unsafe { be_region_frame_int(self.0) }
	}

	pub fn count_rects(&self) -> usize {
		unsafe { be_region_count_rects(self.0) as usize }
	}

	pub fn rect_at(&self, index: usize) -> Option<clipping_rect> {
		(index < self.count_rects()).then(|| unsafe { be_region_rect_at_int(self.0, index as i32) })
	}

	/// Every rect, in `BRegion`'s banded order.
	pub fn rects(&self) -> Vec<clipping_rect> {
		(0..self.count_rects())
			.map(|i| unsafe { be_region_rect_at_int(self.0, i as i32) })
			.collect()
	}

	pub fn is_empty(&self) -> bool {
		self.count_rects() == 0
	}

	pub fn intersects(&self, rect: clipping_rect) -> bool {
		unsafe { be_region_intersects(self.0, rect) }
	}

	pub fn contains(&self, x: i32, y: i32) -> bool {
		unsafe { be_region_contains(self.0, x, y) }
	}

	pub fn offset_by(&mut self, x: i32, y: i32) {
		unsafe { be_region_offset_by(self.0, x, y) }
	}

	pub fn scale_by(&mut self, x: f32, y: f32) {
		unsafe { be_region_scale_by(self.0, x, y) }
	}

	pub fn make_empty(&mut self) {
		unsafe { be_region_make_empty(self.0) }
	}

	pub fn include_rect(&mut self, rect: clipping_rect) {
		unsafe { be_region_include_rect(self.0, rect) }
	}

	pub fn include(&mut self, other: &Region) {
		unsafe { be_region_include(self.0, other.0) }
	}

	pub fn exclude_rect(&mut self, rect: clipping_rect) {
		unsafe { be_region_exclude_rect(self.0, rect) }
	}

	pub fn exclude(&mut self, other: &Region) {
		unsafe { be_region_exclude(self.0, other.0) }
	}

	pub fn intersect_with(&mut self, other: &Region) {
		unsafe { be_region_intersect_with(self.0, other.0) }
	}

	pub fn exclusive_include(&mut self, other: &Region) {
		unsafe { be_region_exclusive_include(self.0, other.0) }
	}
}

impl Default for Region {
	fn default() -> Self {
		Region::new()
	}
}

impl Clone for Region {
	fn clone(&self) -> Self {
		let raw = unsafe { be_region_clone(self.0) };
		assert!(!raw.is_null(), "out of memory");
		Region(raw)
	}

	fn clone_from(&mut self, source: &Self) {
		unsafe { be_region_assign(self.0, source.0) }
	}
}

impl PartialEq for Region {
	fn eq(&self, other: &Self) -> bool {
		unsafe { be_region_equals(self.0, other.0) }
	}
}

impl core::fmt::Debug for Region {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		f.debug_struct("Region")
			.field("frame", &self.frame())
			.field("rects", &self.rects())
			.finish()
	}
}

impl Drop for Region {
	fn drop(&mut self) {
		unsafe { be_region_delete(self.0) }
	}
}
