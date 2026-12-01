//! app_server's `View` (src/servers/app/View.cpp) in Rust: the server side
//! of a `BView`, in a window's view tree.
//!
//! A port, begun: what `AS_VIEW_CREATE` and `AS_VIEW_CREATE_ROOT` carry,
//! the tree, and the geometry drawing needs (a view's frame on screen, the
//! part of the window it covers without its children). Scrolling, resizing,
//! event masks, cursors and the like come later.

use as_draw_state::DrawState;
use be_link_receiver::LinkReceiver;
use be_region::Region;
use be_status::Result;
use be_wire::{clipping_rect, rgb_color, BPoint, BRect};

/// `B_NULL_TOKEN`: the parent of the top view.
pub const NULL_TOKEN: i32 = -1;

/// What `_CreateView()` reads, in its order.
#[derive(Debug, Clone)]
pub struct ViewInfo {
	pub token: i32,
	pub name: String,
	/// In the parent's coordinates.
	pub frame: BRect,
	pub scrolling_offset: BPoint,
	pub resize_mask: u32,
	pub event_mask: u32,
	pub event_options: u32,
	pub flags: u32,
	pub hidden: bool,
	pub view_color: rgb_color,
	pub parent_token: i32,
}

impl ViewInfo {
	pub fn read(link: &mut LinkReceiver) -> Result<Self> {
		Ok(ViewInfo {
			token: link.read()?,
			name: String::from_utf8_lossy(&link.read_string()?).into_owned(),
			frame: link.read()?,
			scrolling_offset: link.read()?,
			resize_mask: link.read()?,
			event_mask: link.read()?,
			event_options: link.read()?,
			flags: link.read()?,
			hidden: link.read()?,
			view_color: link.read()?,
			parent_token: link.read()?,
		})
	}
}

#[derive(Debug)]
pub struct View {
	pub info: ViewInfo,
	pub state: DrawState,
	pub children: Vec<View>,
}

impl View {
	pub fn new(info: ViewInfo) -> Self {
		View {
			info,
			state: DrawState::default(),
			children: Vec::new(),
		}
	}

	pub fn token(&self) -> i32 {
		self.info.token
	}

	pub fn is_hidden(&self) -> bool {
		self.info.hidden
	}

	pub fn view_color(&self) -> rgb_color {
		self.info.view_color
	}

	/// The view with `token` in this tree.
	pub fn find(&self, token: i32) -> Option<&View> {
		if self.token() == token {
			return Some(self);
		}
		self.children.iter().find_map(|child| child.find(token))
	}

	pub fn find_mut(&mut self, token: i32) -> Option<&mut View> {
		if self.token() == token {
			return Some(self);
		}
		self.children
			.iter_mut()
			.find_map(|child| child.find_mut(token))
	}

	/// `AddChild()`.
	pub fn add_child(&mut self, child: View) {
		self.children.push(child);
	}

	/// Every view of the tree, parents before children, with the offset of
	/// its frame's origin in window coordinates.
	pub fn walk<'a>(&'a self, origin: BPoint, out: &mut Vec<(&'a View, BPoint)>) {
		let left_top = BPoint {
			x: origin.x + self.info.frame.left,
			y: origin.y + self.info.frame.top,
		};
		out.push((self, left_top));
		for child in &self.children {
			child.walk(left_top, out);
		}
	}

	/// Where the view's frame lies in window coordinates.
	pub fn window_frame(&self, token: i32) -> Option<BRect> {
		let mut all = Vec::new();
		self.walk(
			BPoint {
				x: -self.info.frame.left,
				y: -self.info.frame.top,
			},
			&mut all,
		);
		all.into_iter()
			.find(|(view, _)| view.token() == token)
			.map(|(view, left_top)| BRect {
				left: left_top.x,
				top: left_top.y,
				right: left_top.x + view.info.frame.right - view.info.frame.left,
				bottom: left_top.y + view.info.frame.bottom - view.info.frame.top,
			})
	}

	/// The part of the window (in window coordinates, inclusive pixels) a
	/// view draws to: its frame, inside its parents', without its shown
	/// children (the C++ View::_ComputeClipping() without B_DRAW_ON_CHILDREN
	/// and user clipping). `None` if it is hidden or not in this tree.
	pub fn clipping(&self, token: i32) -> Option<Region> {
		self.clipping_inside(
			token,
			BPoint {
				x: -self.info.frame.left,
				y: -self.info.frame.top,
			},
			None,
		)
	}

	fn clipping_inside(
		&self,
		token: i32,
		origin: BPoint,
		parent: Option<&Region>,
	) -> Option<Region> {
		if self.info.hidden {
			return None;
		}
		let left_top = BPoint {
			x: origin.x + self.info.frame.left,
			y: origin.y + self.info.frame.top,
		};
		let mut mine = Region::from_rect(pixels(BRect {
			left: left_top.x,
			top: left_top.y,
			right: left_top.x + self.info.frame.right - self.info.frame.left,
			bottom: left_top.y + self.info.frame.bottom - self.info.frame.top,
		}));
		if let Some(parent) = parent {
			mine.intersect_with(parent);
		}
		if self.token() == token {
			for child in self.children.iter().filter(|c| !c.info.hidden) {
				let f = child.info.frame;
				mine.exclude_rect(pixels(BRect {
					left: left_top.x + f.left,
					top: left_top.y + f.top,
					right: left_top.x + f.right,
					bottom: left_top.y + f.bottom,
				}));
			}
			return Some(mine);
		}
		self.children
			.iter()
			.find_map(|child| child.clipping_inside(token, left_top, Some(&mine)))
	}
}

/// The pixels a rect covers, as `BRegion::Include(BRect)` takes them
/// (its edges rounded the same way).
pub fn pixels(rect: BRect) -> clipping_rect {
	clipping_rect {
		left: rect.left.floor() as i32,
		top: rect.top.floor() as i32,
		right: rect.right.ceil() as i32,
		bottom: rect.bottom.ceil() as i32,
	}
}
