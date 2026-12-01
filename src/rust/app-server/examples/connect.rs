//! A client connecting to the Rust app_server as BApplication does
//! (AppMisc's get_desktop(), then BApplication::_ConnectToServer()): finds
//! the server by signature, asks for its desktop, sends AS_CREATE_APP,
//! reads the shared read-only memory, sends a request the server does not
//! handle yet, and quits. For a target (needs `link`):
//!
//!     connect [server signature]

use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_message::Message;
use be_messenger::Messenger;
use be_proto::wire::server_read_only_memory;
use std::ffi::CString;

extern "C" {
	#[link_name = "getuid"]
	fn libc_getuid() -> u32;
}

fn fail(what: &str) -> ! {
	eprintln!("connect: {what}");
	std::process::exit(1)
}

fn main() {
	let signature = std::env::args()
		.nth(1)
		.unwrap_or_else(|| "application/x-vnd.vos-rust-app-server-test".into());

	// get_desktop(): AS_GET_DESKTOP as a BMessage to the server
	let server = Messenger::for_signature(&signature, -1)
		.unwrap_or_else(|e| fail(&format!("no {signature}: {e}")));
	let mut request = Message::new(be_proto::AS_GET_DESKTOP as u32);
	request
		.add_int32("user", unsafe { libc_getuid() } as i32)
		.unwrap();
	request
		.add_int32("version", be_proto::wire::AS_PROTOCOL_VERSION as i32)
		.unwrap();
	let reply = server
		.send_and_wait(&mut request, None, Some(5_000_000))
		.unwrap_or_else(|e| fail(&format!("AS_GET_DESKTOP: {e}")));
	let desktop_port = reply
		.find_int32("port", 0)
		.unwrap_or_else(|_| fail("no desktop port"));
	println!("desktop port {desktop_port}");

	// _ConnectToServer(): AS_CREATE_APP on a link
	let name = CString::new("connect reply").unwrap();
	let reply_port = unsafe { libroot_sys::create_port(100, name.as_ptr()) };
	let team = server_team_of_self();
	let mut link = LinkSender::new(desktop_port);
	link.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	link.attach(&reply_port).unwrap();
	link.attach(&reply_port).unwrap(); // looper port: none here
	link.attach(&team).unwrap();
	link.attach(&-1i32).unwrap(); // handler token
	link.attach_string(b"application/x-vnd.vos-rust-connect", None)
		.unwrap();
	link.flush(None, true).unwrap();

	let mut receiver = LinkReceiver::new(reply_port);
	let code = receiver
		.get_next_message(Some(5_000_000))
		.unwrap_or_else(|e| fail(&format!("no reply: {e}")));
	if code != libroot_sys::B_OK {
		fail(&format!("AS_CREATE_APP: {code}"));
	}
	let app_port: i32 = receiver.read().unwrap();
	let area: i32 = receiver.read().unwrap();
	let server_team: i32 = receiver.read().unwrap();
	println!("server app port {app_port}, shared area {area}, server team {server_team}");

	// the shared read-only memory, as ServerMemoryAllocator maps it
	let mut address: *mut core::ffi::c_void = core::ptr::null_mut();
	let area_name = CString::new("server read only").unwrap();
	let clone = unsafe {
		libroot_sys::clone_area(
			area_name.as_ptr(),
			&mut address,
			libroot_sys::B_ANY_ADDRESS as u32,
			libroot_sys::B_READ_AREA as u32,
			area,
		)
	};
	if clone < 0 {
		fail(&format!("clone_area: {clone}"));
	}
	let shared = unsafe { &*(address as *const server_read_only_memory) };
	let panel = shared.colors[0];
	println!(
		"panel background {},{},{}; device scale {}; dark mode {}",
		panel.red, panel.green, panel.blue, shared.device_scale, shared.dark_mode
	);

	// a request the server does not handle yet
	let mut app = LinkSender::new(app_port);
	app.set_target_team(server_team);
	app.start_message(be_proto::AS_GET_WINDOW_LIST, 0).unwrap();
	app.flush(None, true).unwrap();
	let code = receiver.get_next_message(Some(5_000_000)).unwrap();
	println!(
		"AS_GET_WINDOW_LIST: {code} (B_ERROR is {})",
		libroot_sys::B_ERROR
	);

	// ~BApplication(): B_QUIT_REQUESTED
	app.start_message(i32::from_be_bytes(*b"_QRQ"), 0).unwrap();
	app.flush(None, false).unwrap();
	println!("done");
}

fn server_team_of_self() -> i32 {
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
