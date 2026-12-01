//! A client drawing in windows of the Rust app_server, sending what BWindow
//! and BView send: connects, creates a window with a root view and a child,
//! shows it, fills and strokes in both views, then a second window in front
//! that covers part of the first. For a target (needs `link`); run the
//! server with VOS_RUST_AS_DUMP=FILE to get the frame buffer as a PPM.
//!
//!     window [server signature]

use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_message::Message;
use be_messenger::Messenger;
use be_proto::wire as proto;
use be_wire::{rgb_color, BPoint, BRect};
use std::ffi::CString;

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

struct Window {
	link: LinkSender,
}

impl Window {
	fn create(app_port: i32, server_team: i32, frame: BRect, title: &[u8]) -> Window {
		let reply_port = port("window reply");
		let mut link = LinkSender::new(app_port);
		link.set_target_team(server_team);
		link.start_message(be_proto::AS_CREATE_WINDOW, 0).unwrap();
		link.attach(&frame).unwrap();
		link.attach(&1u32).unwrap();
		link.attach(&0u32).unwrap();
		link.attach(&0u32).unwrap();
		link.attach(&0u32).unwrap();
		link.attach(&9i32).unwrap();
		link.attach(&reply_port).unwrap();
		link.attach(&reply_port).unwrap();
		link.attach_string(title, None).unwrap();
		link.flush(None, true).unwrap();
		let mut reply = LinkReceiver::new(reply_port);
		assert_eq!(
			reply.get_next_message(Some(5_000_000)).unwrap(),
			libroot_sys::B_OK
		);
		let window_port: i32 = reply.read().unwrap();
		let mut link = LinkSender::new(window_port);
		link.set_target_team(server_team);
		Window { link }
	}

	fn view(&mut self, token: i32, parent: i32, frame: BRect, view_color: rgb_color) {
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
		l.flush(None, false).unwrap();
		self.current(token);
		let info = proto::ViewSetStateInfo {
			penSize: 1.0,
			highColor: color(0, 0, 0),
			lowColor: color(255, 255, 255),
			pattern: proto::pattern { data: [0xff; 8] },
			scale: 1.0,
			miterLimit: 10.0,
			..Default::default()
		};
		let l = &mut self.link;
		l.start_message(be_proto::AS_VIEW_SET_STATE, 0).unwrap();
		l.attach(&info).unwrap();
		l.attach(&[1.0f64, 0.0, 0.0, 1.0, 0.0, 0.0]).unwrap();
		l.attach(&false).unwrap();
		l.flush(None, false).unwrap();
	}

	fn current(&mut self, token: i32) {
		self.link
			.start_message(be_proto::AS_SET_CURRENT_VIEW, 0)
			.unwrap();
		self.link.attach(&token).unwrap();
	}

	fn show(&mut self) {
		self.link
			.start_message(be_proto::AS_SHOW_OR_HIDE_WINDOW, 0)
			.unwrap();
		self.link.attach(&0i32).unwrap();
		self.link.flush(None, false).unwrap();
	}

	fn high_color(&mut self, c: rgb_color) {
		self.link
			.start_message(be_proto::AS_VIEW_SET_HIGH_COLOR, 0)
			.unwrap();
		self.link.attach(&c).unwrap();
	}

	fn fill(&mut self, r: BRect) {
		self.link.start_message(be_proto::AS_FILL_RECT, 0).unwrap();
		self.link.attach(&r).unwrap();
	}

	fn line(&mut self, a: BPoint, b: BPoint) {
		self.link
			.start_message(be_proto::AS_STROKE_LINE, 0)
			.unwrap();
		self.link
			.attach(&proto::ViewStrokeLineInfo {
				startPoint: a,
				endPoint: b,
			})
			.unwrap();
	}

	fn flush(&mut self) {
		self.link.flush(None, false).unwrap();
	}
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
	let mut link = LinkSender::new(desktop_port);
	link.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&team()).unwrap();
	link.attach(&-1i32).unwrap();
	link.attach_string(b"application/x-vnd.vos-rust-window", None)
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

	// window 1 at (100,100)-(299,249): grey root view, blue child view at
	// (20,20)-(79,79) in it
	let mut back = Window::create(
		app_port,
		server_team,
		rect(100.0, 100.0, 299.0, 249.0),
		b"Back",
	);
	back.view(1, -1, rect(0.0, 0.0, 199.0, 149.0), color(200, 200, 200));
	back.view(2, 1, rect(20.0, 20.0, 79.0, 79.0), color(0, 0, 255));
	back.show();
	// red fill across the root view: the child is not drawn over
	back.current(1);
	back.high_color(color(255, 0, 0));
	back.fill(rect(10.0, 100.0, 189.0, 139.0));
	back.fill(rect(0.0, 0.0, 99.0, 99.0));
	// a black line in the child
	back.current(2);
	back.high_color(color(0, 0, 0));
	back.line(BPoint { x: 0.0, y: 30.0 }, BPoint { x: 59.0, y: 30.0 });
	back.flush();
	std::thread::sleep(std::time::Duration::from_millis(500));

	// window 2 in front, covering the first window's right part
	let mut front = Window::create(
		app_port,
		server_team,
		rect(250.0, 50.0, 399.0, 199.0),
		b"Front",
	);
	front.view(1, -1, rect(0.0, 0.0, 149.0, 149.0), color(0, 160, 0));
	front.show();
	std::thread::sleep(std::time::Duration::from_millis(500));

	// drawing in the back window under the front one stays clipped
	back.current(1);
	back.high_color(color(255, 255, 0));
	back.fill(rect(140.0, 0.0, 199.0, 40.0));
	back.flush();
	std::thread::sleep(std::time::Duration::from_millis(500));
	println!("drawn");

	// Stay connected until told (VOS_RUST_WINDOW_RELEASE names a file to
	// wait for, ten seconds at most): when the client goes, its windows go.
	if let Ok(release) = std::env::var("VOS_RUST_WINDOW_RELEASE") {
		for _ in 0..100 {
			if std::path::Path::new(&release).exists() {
				break;
			}
			std::thread::sleep(std::time::Duration::from_millis(100));
		}
	}
}
