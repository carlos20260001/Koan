//! A client that draws only when the Rust app_server asks, as BWindow does
//! on `_UPDATE_`: AS_BEGIN_UPDATE, the views it names drawn (their Draw()),
//! AS_END_UPDATE. A window in front covers part of the back window, then
//! goes; the back window is asked to redraw what that exposes. For a target
//! (needs `link`), with the server run with VOS_RUST_AS_DUMP=FILE:
//!
//!     update [server signature]
//!
//! It waits for the files named by VOS_RUST_STEP1 and VOS_RUST_STEP2 (ten
//! seconds at most each) after printing "front shown" and "redrawn", so the
//! frame can be taken at those points.

use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_message::Message;
use be_messenger::Messenger;
use be_proto::wire as proto;
use be_wire::{rgb_color, BPoint, BRect};
use std::ffi::CString;
use std::time::{Duration, Instant};

extern "C" {
	#[link_name = "getuid"]
	fn libc_getuid() -> u32;
}

fn port(name: &str) -> i32 {
	let name = CString::new(name).unwrap();
	unsafe { libroot_sys::create_port(100, name.as_ptr()) }
}

fn team() -> i32 {
	let mut info = libroot_sys::thread_info::default();
	unsafe {
		libroot_sys::_get_thread_info(
			libroot_sys::find_thread(core::ptr::null()),
			&mut info,
			core::mem::size_of::<libroot_sys::thread_info>(),
		)
	};
	info.team
}

fn rect(l: f32, t: f32, r: f32, b: f32) -> BRect {
	BRect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

fn color(r: u8, g: u8, b: u8) -> rgb_color {
	rgb_color {
		red: r,
		green: g,
		blue: b,
		alpha: 255,
	}
}

fn wait_for(var: &str) {
	let Ok(path) = std::env::var(var) else { return };
	let start = Instant::now();
	while !std::path::Path::new(&path).exists() && start.elapsed() < Duration::from_secs(10) {
		std::thread::sleep(Duration::from_millis(50));
	}
}

struct Window {
	token: i32,
	link: LinkSender,
	reply: LinkReceiver,
	/// (view token, view color, Draw())
	draws: Vec<(i32, fn(&mut LinkSender))>,
}

impl Window {
	fn create(
		app_port: i32,
		server_team: i32,
		looper: i32,
		token: i32,
		frame: BRect,
		title: &[u8],
	) -> Window {
		let reply_port = port("window reply");
		let mut link = LinkSender::new(app_port);
		link.set_target_team(server_team);
		link.start_message(be_proto::AS_CREATE_WINDOW, 0).unwrap();
		link.attach(&frame).unwrap();
		for v in [1u32, 0, 0, 0] {
			link.attach(&v).unwrap();
		}
		link.attach(&token).unwrap();
		link.attach(&reply_port).unwrap();
		link.attach(&looper).unwrap();
		link.attach_string(title, None).unwrap();
		link.flush(None, true).unwrap();
		let mut reply = LinkReceiver::new(reply_port);
		assert_eq!(
			reply.get_next_message(Some(5_000_000)).unwrap(),
			libroot_sys::B_OK
		);
		let window_port: i32 = reply.read().unwrap();
		for _ in 0..5 {
			let _: f32 = reply.read().unwrap_or_default();
		}
		let mut link = LinkSender::new(window_port);
		link.set_target_team(server_team);
		Window {
			token,
			link,
			reply,
			draws: Vec::new(),
		}
	}

	fn view(
		&mut self,
		token: i32,
		parent: i32,
		frame: BRect,
		view_color: rgb_color,
		draw: fn(&mut LinkSender),
	) {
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
		for _ in 0..4 {
			l.attach(&0u32).unwrap();
		}
		l.attach(&false).unwrap();
		l.attach(&view_color).unwrap();
		l.attach(&parent).unwrap();
		l.start_message(be_proto::AS_SET_CURRENT_VIEW, 0).unwrap();
		l.attach(&token).unwrap();
		let info = proto::ViewSetStateInfo {
			penSize: 1.0,
			highColor: color(0, 0, 0),
			lowColor: color(255, 255, 255),
			pattern: proto::pattern { data: [0xff; 8] },
			scale: 1.0,
			miterLimit: 10.0,
			..Default::default()
		};
		l.start_message(be_proto::AS_VIEW_SET_STATE, 0).unwrap();
		l.attach(&info).unwrap();
		l.attach(&[1.0f64, 0.0, 0.0, 1.0, 0.0, 0.0]).unwrap();
		l.attach(&false).unwrap();
		l.flush(None, false).unwrap();
		self.draws.push((token, draw));
	}

	fn send(&mut self, code: i32, value: Option<i32>) {
		self.link.start_message(code, 0).unwrap();
		if let Some(v) = value {
			self.link.attach(&v).unwrap();
		}
		self.link.flush(None, false).unwrap();
	}

	/// BWindow's `_UPDATE_`: begin, draw the views named, end.
	fn update(&mut self) {
		self.link
			.start_message(be_proto::AS_BEGIN_UPDATE, 0)
			.unwrap();
		self.link.flush(None, true).unwrap();
		if self.reply.get_next_message(Some(5_000_000)).unwrap() != libroot_sys::B_OK {
			return;
		}
		let _origin: BPoint = self.reply.read().unwrap();
		let _w: f32 = self.reply.read().unwrap();
		let _h: f32 = self.reply.read().unwrap();
		let mut tokens = Vec::new();
		loop {
			let token: i32 = self.reply.read().unwrap();
			if token == -1 {
				break;
			}
			let rect: BRect = self.reply.read().unwrap();
			println!("  update view {token}: {rect:?}");
			tokens.push(token);
		}
		for (token, draw) in self.draws.clone() {
			if tokens.contains(&token) {
				self.link
					.start_message(be_proto::AS_SET_CURRENT_VIEW, 0)
					.unwrap();
				self.link.attach(&token).unwrap();
				draw(&mut self.link);
			}
		}
		self.link.start_message(be_proto::AS_END_UPDATE, 0).unwrap();
		self.link.flush(None, false).unwrap();
	}
}

fn high(l: &mut LinkSender, c: rgb_color) {
	l.start_message(be_proto::AS_VIEW_SET_HIGH_COLOR, 0)
		.unwrap();
	l.attach(&c).unwrap();
}

fn fill(l: &mut LinkSender, r: BRect) {
	l.start_message(be_proto::AS_FILL_RECT, 0).unwrap();
	l.attach(&r).unwrap();
}

/// The back window's root view: red fills.
fn draw_root(l: &mut LinkSender) {
	high(l, color(255, 0, 0));
	fill(l, rect(0.0, 0.0, 99.0, 99.0));
	fill(l, rect(10.0, 100.0, 189.0, 139.0));
}

/// Its child: a black line.
fn draw_child(l: &mut LinkSender) {
	high(l, color(0, 0, 0));
	l.start_message(be_proto::AS_STROKE_LINE, 0).unwrap();
	l.attach(&proto::ViewStrokeLineInfo {
		startPoint: BPoint { x: 0.0, y: 30.0 },
		endPoint: BPoint { x: 59.0, y: 30.0 },
	})
	.unwrap();
}

fn nothing(_: &mut LinkSender) {}

/// Handles the looper port's messages for `for_ms`: `_UPDATE_`s, sent on
/// to the window they are for.
fn run_looper(looper: i32, windows: &mut [&mut Window], for_ms: u64) {
	let start = Instant::now();
	let mut buffer = vec![0u8; 65536];
	while start.elapsed() < Duration::from_millis(for_ms) {
		let mut code = 0;
		let size = unsafe {
			libroot_sys::read_port_etc(
				looper,
				&mut code,
				buffer.as_mut_ptr().cast(),
				buffer.len(),
				libroot_sys::B_RELATIVE_TIMEOUT as u32,
				100_000,
			)
		};
		if size < 0 {
			continue;
		}
		let Ok(message) = Message::unflatten(&buffer[..size as usize]) else {
			continue;
		};
		if message.what() == as_window_update() {
			if let Some(window) = windows.iter_mut().find(|w| w.token == message.target()) {
				println!("_UPDATE_ for window {}", window.token);
				window.update();
			}
		}
	}
}

fn as_window_update() -> u32 {
	u32::from_be_bytes(*b"_UPD")
}

fn main() {
	let signature = std::env::args()
		.nth(1)
		.unwrap_or_else(|| "application/x-vnd.vos-rust-app-server-test".into());
	let server = Messenger::for_signature(&signature, -1).expect("no server");
	let mut request = Message::new(be_proto::AS_GET_DESKTOP as u32);
	request
		.add_int32("user", unsafe { libc_getuid() } as i32)
		.unwrap();
	request
		.add_int32("version", proto::AS_PROTOCOL_VERSION as i32)
		.unwrap();
	let reply = server
		.send_and_wait(&mut request, None, Some(5_000_000))
		.expect("AS_GET_DESKTOP");
	let desktop_port = reply.find_int32("port", 0).expect("desktop port");

	let reply_port = port("app reply");
	let looper = port("looper");
	let mut link = LinkSender::new(desktop_port);
	link.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&looper).unwrap();
	link.attach(&team()).unwrap();
	link.attach(&-1i32).unwrap();
	link.attach_string(b"application/x-vnd.vos-rust-update", None)
		.unwrap();
	link.flush(None, true).unwrap();
	let mut receiver = LinkReceiver::new(reply_port);
	assert_eq!(
		receiver.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_OK
	);
	let app_port: i32 = receiver.read().unwrap();
	let _area: i32 = receiver.read().unwrap();
	let server_team: i32 = receiver.read().unwrap();

	let mut back = Window::create(
		app_port,
		server_team,
		looper,
		9,
		rect(100.0, 100.0, 299.0, 249.0),
		b"Back",
	);
	back.view(
		1,
		-1,
		rect(0.0, 0.0, 199.0, 149.0),
		color(200, 200, 200),
		draw_root,
	);
	back.view(
		2,
		1,
		rect(20.0, 20.0, 79.0, 79.0),
		color(0, 0, 255),
		draw_child,
	);
	back.send(be_proto::AS_ENABLE_UPDATES, None);
	back.send(be_proto::AS_SHOW_OR_HIDE_WINDOW, Some(0));
	let mut front = Window::create(
		app_port,
		server_team,
		looper,
		10,
		rect(150.0, 180.0, 349.0, 329.0),
		b"Front",
	);
	front.view(
		1,
		-1,
		rect(0.0, 0.0, 199.0, 149.0),
		color(0, 160, 0),
		nothing,
	);
	front.send(be_proto::AS_ENABLE_UPDATES, None);
	run_looper(looper, &mut [&mut back, &mut front], 700);

	front.send(be_proto::AS_SHOW_OR_HIDE_WINDOW, Some(0));
	run_looper(looper, &mut [&mut back, &mut front], 700);
	println!("front shown");
	wait_for("VOS_RUST_STEP1");

	front.send(be_proto::AS_SHOW_OR_HIDE_WINDOW, Some(1));
	run_looper(looper, &mut [&mut back, &mut front], 700);
	println!("redrawn");
	wait_for("VOS_RUST_STEP2");
}
