//! as-server-window and the desktop's window management: windows created
//! as BWindow creates them, their views, showing and hiding, and the
//! visible regions of overlapping windows. (Pixels need gFontManager, so
//! drawing is checked on a target.)

use app_server::AppServer;
use as_window::DesktopWindows;
use be_host::create_port;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_proto::wire as proto;
use be_wire::{clipping_rect, rgb_color, BPoint, BRect};
use std::time::{Duration, Instant};

const TEAM: i32 = 42;

fn wait_until(mut done: impl FnMut() -> bool) {
	let start = Instant::now();
	while !done() {
		assert!(start.elapsed() < Duration::from_secs(5), "timed out");
		std::thread::sleep(Duration::from_millis(5));
	}
}

fn rect(l: f32, t: f32, r: f32, b: f32) -> BRect {
	BRect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

/// A connected application: its ServerApp's port.
fn connect(desktop_port: i32) -> i32 {
	let reply_port = create_port(TEAM);
	let mut link = LinkSender::new(desktop_port);
	link.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&(reply_port + 1000)).unwrap();
	link.attach(&TEAM).unwrap();
	link.attach(&7i32).unwrap();
	link.attach_string(b"application/x-vnd.test-windows", None)
		.unwrap();
	link.flush(None, true).unwrap();
	let mut reply = LinkReceiver::new(reply_port);
	assert_eq!(
		reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_OK
	);
	reply.read().unwrap()
}

struct TestWindow {
	port: i32,
	link: LinkSender,
	reply: LinkReceiver,
}

/// AS_CREATE_WINDOW as BWindow::_InitData() sends it.
fn create_window(app_port: i32, frame: BRect, title: &[u8]) -> (TestWindow, BRect, [f32; 4]) {
	let reply_port = create_port(TEAM);
	let mut link = LinkSender::new(app_port);
	link.start_message(be_proto::AS_CREATE_WINDOW, 0).unwrap();
	link.attach(&frame).unwrap();
	link.attach(&1u32).unwrap(); // B_TITLED_WINDOW_LOOK
	link.attach(&0u32).unwrap(); // B_NORMAL_WINDOW_FEEL
	link.attach(&0u32).unwrap(); // flags
	link.attach(&0u32).unwrap(); // workspace
	link.attach(&9i32).unwrap(); // the BWindow's token
	link.attach(&reply_port).unwrap();
	link.attach(&(reply_port + 1000)).unwrap(); // looper port
	link.attach_string(title, None).unwrap();
	link.flush(None, true).unwrap();

	let mut reply = LinkReceiver::new(reply_port);
	assert_eq!(
		reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_OK
	);
	let port: i32 = reply.read().unwrap();
	let frame: BRect = reply.read().unwrap();
	let limits = [
		reply.read().unwrap(),
		reply.read().unwrap(),
		reply.read().unwrap(),
		reply.read().unwrap(),
	];
	(
		TestWindow {
			port,
			link: LinkSender::new(port),
			reply,
		},
		frame,
		limits,
	)
}

type UpdateViews = (BPoint, f32, f32, Vec<(i32, BRect)>);

impl TestWindow {
	/// AS_VIEW_CREATE(_ROOT) as BView::_CreateSelf() sends it, and its state.
	fn create_view(&mut self, token: i32, parent: i32, frame: BRect, color: rgb_color) {
		let code = if parent < 0 {
			be_proto::AS_VIEW_CREATE_ROOT
		} else {
			be_proto::AS_VIEW_CREATE
		};
		let l = &mut self.link;
		l.start_message(code, 0).unwrap();
		l.attach(&token).unwrap();
		l.attach_string(b"view", None).unwrap();
		l.attach(&frame).unwrap();
		l.attach(&BPoint { x: 0.0, y: 0.0 }).unwrap();
		l.attach(&0u32).unwrap(); // resizing mode
		l.attach(&0u32).unwrap(); // event mask
		l.attach(&0u32).unwrap(); // event options
		l.attach(&0u32).unwrap(); // flags
		l.attach(&false).unwrap(); // hidden
		l.attach(&color).unwrap();
		l.attach(&parent).unwrap();
		l.flush(None, false).unwrap();
		self.set_current(token);
		let info = proto::ViewSetStateInfo {
			penSize: 1.0,
			highColor: rgb_color {
				red: 0,
				green: 0,
				blue: 0,
				alpha: 255,
			},
			lowColor: rgb_color {
				red: 255,
				green: 255,
				blue: 255,
				alpha: 255,
			},
			pattern: proto::pattern { data: [0xff; 8] },
			scale: 1.0,
			miterLimit: 10.0,
			..Default::default()
		};
		let l = &mut self.link;
		l.start_message(be_proto::AS_VIEW_SET_STATE, 0).unwrap();
		l.attach(&info).unwrap();
		l.attach(&[1.0f64, 0.0, 0.0, 1.0, 0.0, 0.0]).unwrap();
		l.attach(&false).unwrap(); // no clipping region
		l.flush(None, false).unwrap();
	}

	fn set_current(&mut self, token: i32) {
		self.link
			.start_message(be_proto::AS_SET_CURRENT_VIEW, 0)
			.unwrap();
		self.link.attach(&token).unwrap();
		self.link.flush(None, false).unwrap();
	}

	fn show(&mut self, show_level: i32) {
		self.link
			.start_message(be_proto::AS_SHOW_OR_HIDE_WINDOW, 0)
			.unwrap();
		self.link.attach(&show_level).unwrap();
		self.link.flush(None, false).unwrap();
	}
}

fn region_rects(windows: &as_desktop::Windows, id: i32) -> Vec<clipping_rect> {
	windows.visible_region(id).rects()
}

fn r(l: i32, t: i32, rr: i32, b: i32) -> clipping_rect {
	clipping_rect {
		left: l,
		top: t,
		right: rr,
		bottom: b,
	}
}

#[test]
fn windows_are_created_shown_and_deleted() {
	let mut server = AppServer::new(0);
	let desktop_port = server.get_desktop(1000, 1, None, 0).unwrap();
	let app = connect(desktop_port);

	let (mut w, frame, limits) = create_window(app, rect(100.0, 50.0, 299.0, 199.0), b"Test");
	assert_eq!(frame, rect(100.0, 50.0, 299.0, 199.0));
	assert_eq!(
		limits,
		[1.0, 32768.0, 1.0, 32768.0],
		"no decorator: Window's defaults"
	);
	let windows = server.desktops()[0].windows().clone();
	assert_eq!(windows.stacking(), [(w.port, false)]);

	w.create_view(
		100,
		-1,
		rect(0.0, 0.0, 199.0, 149.0),
		rgb_color {
			red: 200,
			green: 200,
			blue: 200,
			alpha: 255,
		},
	);
	w.create_view(
		101,
		100,
		rect(10.0, 10.0, 49.0, 49.0),
		rgb_color {
			red: 0,
			green: 0,
			blue: 255,
			alpha: 255,
		},
	);
	w.show(0);
	wait_until(|| windows.stacking() == [(w.port, true)]);
	assert_eq!(region_rects(&windows, w.port), [r(100, 50, 299, 199)]);

	// a request not handled yet that waits for a reply: B_ERROR
	w.link
		.start_message(be_proto::AS_VIEW_GET_COORD, 0)
		.unwrap();
	w.link.flush(None, true).unwrap();
	assert_eq!(
		w.reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_ERROR
	);

	w.show(1);
	wait_until(|| windows.stacking() == [(w.port, false)]);
	assert!(region_rects(&windows, w.port).is_empty());

	// AS_DELETE_WINDOW: B_OK, and the window is gone
	w.link.start_message(be_proto::AS_DELETE_WINDOW, 0).unwrap();
	w.link.flush(None, true).unwrap();
	assert_eq!(
		w.reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_OK
	);
	// the ServerApp lets go of it with its next message
	let mut poke = LinkSender::new(app);
	poke.start_message(be_proto::AS_GET_WINDOW_LIST, 0).unwrap();
	poke.flush(None, false).unwrap();
	wait_until(|| windows.stacking().is_empty());
	server.quit_desktops();
}

#[test]
fn front_windows_cover_back_ones() {
	let mut server = AppServer::new(0);
	let desktop_port = server.get_desktop(1000, 1, None, 0).unwrap();
	let app = connect(desktop_port);
	let windows = server.desktops()[0].windows().clone();
	let grey = rgb_color {
		red: 200,
		green: 200,
		blue: 200,
		alpha: 255,
	};

	let (mut back, _, _) = create_window(app, rect(0.0, 0.0, 99.0, 99.0), b"Back");
	back.create_view(1, -1, rect(0.0, 0.0, 99.0, 99.0), grey);
	back.show(0);
	wait_until(|| !region_rects(&windows, back.port).is_empty());

	let (mut front, _, _) = create_window(app, rect(50.0, 50.0, 149.0, 149.0), b"Front");
	front.create_view(1, -1, rect(0.0, 0.0, 99.0, 99.0), grey);
	front.show(0);
	wait_until(|| !region_rects(&windows, front.port).is_empty());

	assert_eq!(windows.stacking(), [(front.port, true), (back.port, true)]);
	assert_eq!(region_rects(&windows, front.port), [r(50, 50, 149, 149)]);
	assert_eq!(
		region_rects(&windows, back.port),
		[r(0, 0, 99, 49), r(0, 50, 49, 99)]
	);

	front.show(1);
	wait_until(|| region_rects(&windows, back.port) == [r(0, 0, 99, 99)]);
	server.quit_desktops();
}

/// A window whose looper port is real, so `_UPDATE_` can be read.
fn create_updating_window(app_port: i32, frame: BRect, title: &[u8]) -> (TestWindow, i32) {
	let reply_port = create_port(TEAM);
	let looper_port = create_port(TEAM);
	let mut link = LinkSender::new(app_port);
	link.start_message(be_proto::AS_CREATE_WINDOW, 0).unwrap();
	link.attach(&frame).unwrap();
	link.attach(&1u32).unwrap();
	link.attach(&0u32).unwrap();
	link.attach(&0u32).unwrap();
	link.attach(&0u32).unwrap();
	link.attach(&9i32).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&looper_port).unwrap();
	link.attach_string(title, None).unwrap();
	link.flush(None, true).unwrap();
	let mut reply = LinkReceiver::new(reply_port);
	assert_eq!(
		reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_OK
	);
	let port: i32 = reply.read().unwrap();
	for _ in 0..5 {
		let _: f32 = reply.read().unwrap_or_default();
	}
	(
		TestWindow {
			port,
			link: LinkSender::new(port),
			reply,
		},
		looper_port,
	)
}

/// Waits for the next message on a BWindow's looper port and returns its
/// what code and target token.
fn next_client_message(looper_port: i32) -> (u32, i32) {
	let start = Instant::now();
	loop {
		if let Some(raw) = be_host::take(looper_port) {
			let message = be_message::Message::unflatten(&raw.data).unwrap();
			return (message.what(), message.target());
		}
		assert!(
			start.elapsed() < Duration::from_secs(5),
			"no message for the client"
		);
		std::thread::sleep(Duration::from_millis(5));
	}
}

impl TestWindow {
	fn send(&mut self, code: i32) {
		self.link.start_message(code, 0).unwrap();
		self.link.flush(None, false).unwrap();
	}

	/// AS_BEGIN_UPDATE as BWindow sends it for `_UPDATE_`: the window's
	/// left-top, size, and the views to draw with their update rects.
	fn begin_update(&mut self) -> Result<UpdateViews, i32> {
		self.link
			.start_message(be_proto::AS_BEGIN_UPDATE, 0)
			.unwrap();
		self.link.flush(None, true).unwrap();
		let code = self.reply.get_next_message(Some(5_000_000)).unwrap();
		if code != libroot_sys::B_OK {
			return Err(code);
		}
		let origin = self.reply.read().unwrap();
		let width = self.reply.read().unwrap();
		let height = self.reply.read().unwrap();
		let mut views = Vec::new();
		loop {
			let token: i32 = self.reply.read().unwrap();
			if token == -1 {
				break;
			}
			views.push((token, self.reply.read().unwrap()));
		}
		Ok((origin, width, height, views))
	}
}

#[test]
fn exposed_windows_are_asked_to_redraw() {
	let mut server = AppServer::new(0);
	let desktop_port = server.get_desktop(1000, 1, None, 0).unwrap();
	let app = connect(desktop_port);
	let grey = rgb_color {
		red: 200,
		green: 200,
		blue: 200,
		alpha: 255,
	};
	let windows = server.desktops()[0].windows().clone();

	let (mut w, looper) = create_updating_window(app, rect(100.0, 50.0, 299.0, 199.0), b"Updating");
	w.create_view(100, -1, rect(0.0, 0.0, 199.0, 149.0), grey);
	w.create_view(101, 100, rect(10.0, 10.0, 49.0, 49.0), grey);

	// no update requested yet
	assert_eq!(w.begin_update().unwrap_err(), libroot_sys::B_ERROR);

	// shown before updates are enabled: the request waits for them
	w.show(0);
	wait_until(|| !region_rects(&windows, w.port).is_empty());
	std::thread::sleep(Duration::from_millis(50));
	assert!(
		be_host::take(looper).is_none(),
		"updates are off until enabled"
	);
	w.send(be_proto::AS_ENABLE_UPDATES);
	assert_eq!(
		next_client_message(looper),
		(as_window::UPDATE, 9),
		"_UPDATE_ to the BWindow's handler"
	);

	let (origin, width, height, views) = w.begin_update().unwrap();
	assert_eq!(origin, BPoint { x: 100.0, y: 50.0 });
	assert_eq!((width, height), (199.0, 149.0));
	assert_eq!(
		views,
		[
			(100, rect(100.0, 50.0, 299.0, 199.0)),
			(101, rect(110.0, 60.0, 149.0, 99.0))
		]
	);
	w.send(be_proto::AS_END_UPDATE);
	std::thread::sleep(Duration::from_millis(50));
	assert!(be_host::take(looper).is_none(), "nothing more to redraw");

	// a window in front covers part of it, then goes: only that part is
	// asked for
	let (mut front, _) = create_updating_window(app, rect(250.0, 0.0, 399.0, 99.0), b"Front");
	front.create_view(1, -1, rect(0.0, 0.0, 149.0, 99.0), grey);
	front.show(0);
	wait_until(|| !region_rects(&windows, front.port).is_empty());
	front.show(1);
	assert_eq!(next_client_message(looper), (as_window::UPDATE, 9));
	let (_, _, _, views) = w.begin_update().unwrap();
	assert_eq!(views, [(100, rect(250.0, 50.0, 299.0, 99.0))]);
	w.send(be_proto::AS_END_UPDATE);
	server.quit_desktops();
}
