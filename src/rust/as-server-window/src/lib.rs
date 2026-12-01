//! app_server's `ServerWindow` (src/servers/app/ServerWindow.cpp) in Rust:
//! the server side of one `BWindow`, with a port and a thread of its own.
//!
//! A port, begun. What the client sees is the C++ server's: a port named
//! after the window's title; as the first message on the window's reply
//! port `B_OK`, that port, the frame and the size limits; `B_OK` to
//! `AS_DELETE_WINDOW`; and `B_ERROR` to every request it does not handle
//! yet that waits for a reply, as the C++ ServerWindow answers codes it does
//! not know.
//!
//! Handled so far: the view tree (`AS_VIEW_CREATE_ROOT`, `AS_VIEW_CREATE`),
//! the current view (`AS_SET_CURRENT_VIEW`), its state (`AS_VIEW_SET_STATE`,
//! high, low and view colors), showing and hiding (`AS_SHOW_OR_HIDE_WINDOW`),
//! updates (`AS_ENABLE_UPDATES`, `AS_DISABLE_UPDATES`, `AS_BEGIN_UPDATE`,
//! `AS_END_UPDATE`; `_UPDATE_` goes to the client when part of the window
//! is exposed), and drawing filled and stroked rects and lines, clipped to
//! the view, to the window's visible region and to the update session.
//! Fonts and text, the other drawing calls, moving and resizing, and the
//! rest come next.

use as_message_looper::create_port;
use as_view::{View, ViewInfo};
use as_window::ClientTarget;
use as_window::{limit_window_coordinate, lock, DesktopWindows, SharedWindow, Window};
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_proto::wire as proto;
use be_region::Region;
use be_status::{Error, Result};
use be_wire::{rgb_color, BPoint, BRect};
use libroot_sys::{port_id, team_id};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;

/// The window's client: the `BWindow`, as `AS_CREATE_WINDOW` names it.
#[derive(Debug, Clone, Copy)]
pub struct Client {
	pub reply_port: port_id,
	pub looper_port: port_id,
	pub team: team_id,
	/// The `BWindow`'s handler token.
	pub token: i32,
}

/// What `AS_CREATE_WINDOW` asks for.
#[derive(Debug, Clone)]
pub struct WindowRequest {
	pub frame: BRect,
	pub look: u32,
	pub feel: u32,
	pub flags: u32,
	pub workspaces: u32,
	pub title: String,
}

impl WindowRequest {
	/// The frame as ServerApp::_CreateWindow() passes it on: coordinates
	/// limited, and made valid.
	pub fn limited_frame(&self) -> BRect {
		let mut frame = BRect {
			left: limit_window_coordinate(self.frame.left),
			top: limit_window_coordinate(self.frame.top),
			right: limit_window_coordinate(self.frame.right),
			bottom: limit_window_coordinate(self.frame.bottom),
		};
		if !(frame.left <= frame.right && frame.top <= frame.bottom) {
			// make sure we pass a valid rectangle to ServerWindow
			frame.right = frame.left + 1.0;
			frame.bottom = frame.top + 1.0;
		}
		frame
	}
}

pub struct ServerWindow {
	port: port_id,
	window: SharedWindow,
	desktop: Arc<dyn DesktopWindows>,
	client: Client,
	thread: Option<JoinHandle<()>>,
}

impl ServerWindow {
	/// `ServerWindow()` and `Init()`: the window's port, its Window, added
	/// to the desktop (hidden).
	pub fn new(
		desktop: Arc<dyn DesktopWindows>,
		client: Client,
		request: &WindowRequest,
	) -> Result<Self> {
		let title = if request.title.is_empty() {
			"Unnamed Window"
		} else {
			&request.title
		};
		let port = create_port(100, title)?;
		let mut window = Window::new(
			port,
			title,
			request.limited_frame(),
			request.look,
			request.feel,
			request.flags,
			request.workspaces,
		);
		// the BWindow's handler, where _UPDATE_ goes
		window.client = Some(ClientTarget {
			looper_port: client.looper_port,
			team: client.team,
			token: client.token,
		});
		let window = Arc::new(Mutex::new(window));
		desktop.add_window(window.clone());
		Ok(ServerWindow {
			port,
			window,
			desktop,
			client,
			thread: None,
		})
	}

	pub fn port(&self) -> port_id {
		self.port
	}

	pub fn window(&self) -> &SharedWindow {
		&self.window
	}

	pub fn is_running(&self) -> bool {
		self.thread.as_ref().is_some_and(|t| !t.is_finished())
	}

	/// `Run()`: the reply to the client, then its messages.
	pub fn run(&mut self) -> Result<()> {
		let mut looper = Looper {
			port: self.port,
			window: self.window.clone(),
			desktop: self.desktop.clone(),
			client: self.client,
			current_view: None,
		};
		let name = lock(&self.window).title.clone();
		let thread = std::thread::Builder::new()
			.name(name)
			.spawn(move || looper.message_loop())
			.map_err(|_| Error::NO_MEMORY)?;
		self.thread = Some(thread);
		Ok(())
	}

	/// Ends the window (`kMsgQuitLooper`) and waits for it.
	pub fn quit(&mut self) {
		if let Some(thread) = self.thread.take() {
			if !thread.is_finished() {
				let _ = as_message_looper::post_message(
					self.port,
					as_message_looper::QUIT_LOOPER,
					None,
				);
			}
			let _ = thread.join();
		}
	}
}

impl Drop for ServerWindow {
	fn drop(&mut self) {
		self.quit();
		self.desktop.remove_window(self.port);
		unsafe { libroot_sys::delete_port(self.port) };
	}
}

/// The window's thread.
struct Looper {
	port: port_id,
	window: SharedWindow,
	desktop: Arc<dyn DesktopWindows>,
	client: Client,
	current_view: Option<i32>,
}

impl Looper {
	/// `_MessageLooper()`.
	fn message_loop(&mut self) {
		// Send a reply to our window - it is expecting our port and some
		// other info.
		let mut reply = LinkSender::new(self.client.reply_port);
		reply.set_target_team(self.client.team);
		let (frame, (min_width, max_width, min_height, max_height)) = {
			let window = lock(&self.window);
			(window.frame, window.size_limits())
		};
		let hello = reply
			.start_message(libroot_sys::B_OK, 0)
			.and_then(|_| reply.attach(&self.port))
			.and_then(|_| reply.attach(&frame))
			.and_then(|_| reply.attach(&(min_width as f32)))
			.and_then(|_| reply.attach(&(max_width as f32)))
			.and_then(|_| reply.attach(&(min_height as f32)))
			.and_then(|_| reply.attach(&(max_height as f32)))
			.and_then(|_| reply.flush(None, false));
		if let Err(error) = hello {
			eprintln!("ServerWindow: cannot reach the client: {error}");
		}

		let mut link = LinkReceiver::new(self.port);
		link.set_cap_aware(true);
		loop {
			let code = match link.get_next_message(None) {
				Ok(code) => code,
				Err(_) => {
					// that shouldn't happen, it's our port
					println!("Someone deleted our message port!");
					break;
				}
			};
			if code == be_proto::AS_DELETE_WINDOW || code == as_message_looper::QUIT_LOOPER {
				if code == be_proto::AS_DELETE_WINDOW {
					let _ = reply
						.start_message(libroot_sys::B_OK, 0)
						.and_then(|_| reply.flush(None, false));
				}
				break;
			}
			self.dispatch(code, &mut link, &mut reply);
		}
		// ~ServerWindow(): off the desktop
		self.desktop.hide_window(self.port);
	}

	fn unhandled(&self, code: i32, link: &LinkReceiver, reply: &mut LinkSender) {
		let name = be_proto::opcode_name(code).unwrap_or("?");
		println!(
			"ServerWindow {}: unhandled message code {code} ({name})",
			lock(&self.window).title
		);
		if link.needs_reply() {
			let _ = reply
				.start_message(libroot_sys::B_ERROR, 0)
				.and_then(|_| reply.flush(None, false));
		}
	}

	/// `_DispatchMessage()`.
	fn dispatch(&mut self, code: i32, link: &mut LinkReceiver, reply: &mut LinkSender) {
		match code {
			be_proto::AS_VIEW_CREATE_ROOT => {
				if self.current_view.is_some() {
					eprintln!("ServerWindow: AS_VIEW_CREATE_ROOT: fCurrentView already set!!");
					return;
				}
				let Ok(info) = ViewInfo::read(link) else {
					return;
				};
				let token = info.token;
				lock(&self.window).top_view = Some(View::new(info));
				self.current_view = Some(token);
			}
			be_proto::AS_VIEW_CREATE => {
				let Ok(info) = ViewInfo::read(link) else {
					return;
				};
				let parent = info.parent_token;
				let mut window = lock(&self.window);
				match window
					.top_view
					.as_mut()
					.and_then(|top| top.find_mut(parent))
				{
					Some(parent) => parent.add_child(View::new(info)),
					None => eprintln!("ServerWindow: AS_VIEW_CREATE: parent or newView NULL!!"),
				}
			}
			be_proto::AS_SHOW_OR_HIDE_WINDOW => {
				let Ok(show_level) = link.read::<i32>() else {
					return;
				};
				lock(&self.window).show_level = show_level;
				if show_level <= 0 {
					self.desktop.show_window(self.port);
				} else {
					self.desktop.hide_window(self.port);
				}
			}
			be_proto::AS_ENABLE_UPDATES => lock(&self.window).enable_updates(),
			be_proto::AS_DISABLE_UPDATES => lock(&self.window).disable_updates(),
			be_proto::AS_BEGIN_UPDATE => self.begin_update(reply),
			be_proto::AS_END_UPDATE => lock(&self.window).end_update(),
			be_proto::AS_SET_CURRENT_VIEW => {
				let Ok(token) = link.read::<i32>() else {
					return;
				};
				let exists = lock(&self.window)
					.top_view
					.as_ref()
					.is_some_and(|top| top.find(token).is_some());
				if exists {
					self.current_view = Some(token);
				} else {
					eprintln!("ServerWindow: AS_SET_CURRENT_VIEW: no view {token}");
				}
			}
			_ => match self.current_view {
				None => {
					eprintln!("ServerWindow received code {code} before top_view attached.");
					if link.needs_reply() {
						let _ = reply
							.start_message(libroot_sys::B_ERROR, 0)
							.and_then(|_| reply.flush(None, false));
					}
				}
				Some(view) => self.dispatch_view_message(code, view, link, reply),
			},
		}
	}

	/// `AS_BEGIN_UPDATE` (Window::BeginUpdate()): `B_OK`, the window's
	/// left-top, width and height, then each view in the dirty region with
	/// the frame of its part of it (screen coordinates), `B_NULL_TOKEN` last;
	/// then the backgrounds of that region. `B_ERROR` if no update was
	/// requested.
	fn begin_update(&self, reply: &mut LinkSender) {
		let visible = self.desktop.visible_region(self.port);
		let answer = (|| -> Option<Result<Region>> {
			let mut window = lock(&self.window);
			let dirty = window.begin_update(&visible)?;
			let frame = window.frame;
			let views = window
				.top_view
				.as_ref()
				.map(|top| views_in_region(top, &dirty, frame))
				.unwrap_or_default();
			let sent = reply
				.start_message(libroot_sys::B_OK, 0)
				.and_then(|_| {
					reply.attach(&BPoint {
						x: frame.left,
						y: frame.top,
					})
				})
				.and_then(|_| reply.attach(&(frame.right - frame.left)))
				.and_then(|_| reply.attach(&(frame.bottom - frame.top)))
				.and_then(|_| {
					for (token, rect) in &views {
						reply.attach(token)?;
						reply.attach(rect)?;
					}
					reply.attach(&as_view::NULL_TOKEN)
				})
				.and_then(|_| reply.flush(None, false));
			Some(sent.map(|_| dirty))
		})();
		match answer {
			None => {
				let _ = reply
					.start_message(libroot_sys::B_ERROR, 0)
					.and_then(|_| reply.flush(None, false));
			}
			Some(Ok(dirty)) => self.desktop.draw_background(self.port, &dirty),
			Some(Err(error)) => eprintln!("ServerWindow: AS_BEGIN_UPDATE reply failed: {error}"),
		}
	}

	/// `_DispatchViewMessage()` and `_DispatchViewDrawingMessage()`.
	fn dispatch_view_message(
		&mut self,
		code: i32,
		view: i32,
		link: &mut LinkReceiver,
		reply: &mut LinkSender,
	) {
		match code {
			be_proto::AS_VIEW_SET_STATE => {
				let mut window = lock(&self.window);
				if let Some(v) = window.top_view.as_mut().and_then(|top| top.find_mut(view)) {
					let _ = v.state.read_from_link(link);
				}
			}
			be_proto::AS_VIEW_SET_HIGH_COLOR
			| be_proto::AS_VIEW_SET_LOW_COLOR
			| be_proto::AS_VIEW_SET_VIEW_COLOR => {
				let Ok(color) = link.read::<rgb_color>() else {
					return;
				};
				let mut window = lock(&self.window);
				if let Some(v) = window.top_view.as_mut().and_then(|top| top.find_mut(view)) {
					match code {
						be_proto::AS_VIEW_SET_HIGH_COLOR => v.state.high_color = color,
						be_proto::AS_VIEW_SET_LOW_COLOR => v.state.low_color = color,
						_ => v.info.view_color = color,
					}
				}
			}
			be_proto::AS_FILL_RECT | be_proto::AS_STROKE_RECT => {
				let Ok(rect) = link.read::<BRect>() else {
					return;
				};
				let fill = code == be_proto::AS_FILL_RECT;
				self.draw(view, &mut |engine, place| {
					let rect = place.rect(rect);
					if fill {
						engine.fill_rect(rect);
					} else {
						engine.stroke_rect(rect);
					}
				});
			}
			be_proto::AS_STROKE_LINE => {
				let Ok(info) = link.read::<proto::ViewStrokeLineInfo>() else {
					return;
				};
				self.draw(view, &mut |engine, place| {
					engine.stroke_line(place.point(info.startPoint), place.point(info.endPoint));
				});
				let mut window = lock(&self.window);
				if let Some(v) = window.top_view.as_mut().and_then(|top| top.find_mut(view)) {
					v.state.pen_location = info.endPoint;
				}
			}
			_ => self.unhandled(code, link, reply),
		}
	}

	/// Draws for `view`: with the window locked, works out where the view
	/// lies on screen and what it may touch; then, unlocked, has the desktop
	/// draw there with the view's state.
	fn draw(
		&self,
		view: i32,
		draw: &mut dyn FnMut(&mut as_drawing_engine::DrawingEngine<'_>, &Place),
	) {
		if !self.desktop.can_draw() {
			return;
		}
		let (place, clipping, state) = {
			let window = lock(&self.window);
			let Some(top) = window.top_view.as_ref() else {
				return;
			};
			let (Some(v), Some(frame), Some(mut clipping)) =
				(top.find(view), top.window_frame(view), top.clipping(view))
			else {
				return;
			};
			let (dx, dy) = (window.frame.left, window.frame.top);
			clipping.offset_by(dx as i32, dy as i32);
			window.restrict_drawing(&mut clipping);
			let place = Place {
				left: dx + frame.left - v.info.scrolling_offset.x,
				top: dy + frame.top - v.info.scrolling_offset.y,
				origin: v.state.origin,
				scale: v.state.scale,
			};
			(place, clipping, v.state.clone())
		};
		self.desktop.draw(self.port, &clipping, &mut |engine| {
			engine.set_high_color(state.high_color);
			engine.set_low_color(state.low_color);
			engine.set_pen_size(state.pen_size * state.scale);
			engine.set_drawing_mode(state.drawing_mode as i32);
			engine.set_pattern(state.pattern);
			engine.set_stroke_mode(
				state.line_cap as i32,
				state.line_join as i32,
				state.miter_limit,
			);
			draw(engine, &place);
		});
	}
}

/// `View::AddTokensForViewsInRegion()`: each shown view, parents first,
/// whose part of the window meets `region` (screen coordinates), with the
/// frame of that part.
fn views_in_region(top: &View, region: &Region, frame: BRect) -> Vec<(i32, BRect)> {
	let mut views = Vec::new();
	top.walk(Default::default(), &mut views);
	views
		.into_iter()
		.filter_map(|(view, _)| {
			let mut part = top.clipping(view.token())?;
			part.offset_by(frame.left as i32, frame.top as i32);
			part.intersect_with(region);
			if part.is_empty() {
				return None;
			}
			let f = part.frame();
			Some((
				view.token(),
				BRect {
					left: f.left as f32,
					top: f.top as f32,
					right: f.right as f32,
					bottom: f.bottom as f32,
				},
			))
		})
		.collect()
}

/// Where a view's coordinates land on screen.
struct Place {
	left: f32,
	top: f32,
	origin: BPoint,
	scale: f32,
}

impl Place {
	fn point(&self, p: BPoint) -> BPoint {
		BPoint {
			x: self.left + self.origin.x + p.x * self.scale,
			y: self.top + self.origin.y + p.y * self.scale,
		}
	}

	fn rect(&self, r: BRect) -> BRect {
		let lt = self.point(BPoint {
			x: r.left,
			y: r.top,
		});
		let rb = self.point(BPoint {
			x: r.right,
			y: r.bottom,
		});
		BRect {
			left: lt.x,
			top: lt.y,
			right: rb.x,
			bottom: rb.y,
		}
	}
}

/// The visible region a desktop reports, for tests.
pub fn visible(desktop: &dyn DesktopWindows, window: &ServerWindow) -> Region {
	desktop.visible_region(window.port())
}
