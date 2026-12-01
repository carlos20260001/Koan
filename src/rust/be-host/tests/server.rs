//! app-server, as-desktop and as-server-app: the Rust server's connection
//! path, with the test as the client, doing what BApplication's
//! _ConnectToServer() does.

use app_server::{AppServer, Refusal};
use as_server_app::signature_leaf;
use be_host::create_port;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_proto::wire::server_read_only_memory;
use std::time::{Duration, Instant};

const CLIENT_TEAM: i32 = 42;

fn wait_until(mut done: impl FnMut() -> bool) {
	let start = Instant::now();
	while !done() {
		assert!(start.elapsed() < Duration::from_secs(5), "timed out");
		std::thread::sleep(Duration::from_millis(5));
	}
}

#[test]
fn get_desktop_checks_version_and_user() {
	let mut server = AppServer::new(1000);
	assert_eq!(
		server.get_desktop(1000, 7, None, 1000),
		Err(Refusal::Version(7))
	);
	assert_eq!(
		server.get_desktop(1001, 1, None, 1000),
		Err(Refusal::User {
			sender: 1000,
			requested: 1001
		})
	);
	assert!(matches!(
		server.get_desktop(1000, 1, None, u32::MAX),
		Err(Refusal::User { .. })
	));

	let port = server.get_desktop(1000, 1, None, 1000).unwrap();
	assert_eq!(
		server.get_desktop(1000, 1, None, 1000),
		Ok(port),
		"the same desktop again"
	);
	assert_eq!(server.desktops().len(), 1);

	// a server running as root serves anyone
	let mut root = AppServer::new(0);
	assert!(root.get_desktop(1001, 1, None, 1000).is_ok());
}

/// The client's half of AS_CREATE_APP; returns the ServerApp's port, the
/// shared area and the server's team, or the error code.
fn create_app(
	desktop_port: i32,
	reply_port: i32,
	signature: &[u8],
) -> Result<(i32, i32, i32), i32> {
	let mut link = LinkSender::new(desktop_port);
	link.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	link.attach(&reply_port).unwrap(); // receiver port of the app
	link.attach(&(reply_port + 1000)).unwrap(); // its looper port
	link.attach(&CLIENT_TEAM).unwrap();
	link.attach(&7i32).unwrap(); // handler token
	link.attach_string(signature, None).unwrap();
	link.flush(None, true).unwrap();

	let mut reply = LinkReceiver::new(reply_port);
	let code = reply.get_next_message(Some(5_000_000)).unwrap();
	if code != libroot_sys::B_OK {
		return Err(code);
	}
	Ok((
		reply.read().unwrap(),
		reply.read().unwrap(),
		reply.read().unwrap(),
	))
}

#[test]
fn applications_connect_and_leave() {
	let mut server = AppServer::new(0);
	let desktop_port = server.get_desktop(1000, 1, None, 0).unwrap();
	let reply_port = create_port(CLIENT_TEAM);

	let (app_port, area, team) =
		create_app(desktop_port, reply_port, b"application/x-vnd.test-client").unwrap();
	assert_eq!(team, 1, "the server's team");
	assert_eq!(area, server.desktops()[0].shared_read_only_area());

	// the client's team owns the ServerApp's port
	let mut info = libroot_sys::port_info::default();
	unsafe {
		libroot_sys::_get_port_info(
			app_port,
			&mut info,
			core::mem::size_of::<libroot_sys::port_info>(),
		)
	};
	assert_eq!(info.team, CLIENT_TEAM);

	// the shared memory holds the system color map and the default colors
	let mut area_info = libroot_sys::area_info::default();
	unsafe {
		libroot_sys::_get_area_info(
			area,
			&mut area_info,
			core::mem::size_of::<libroot_sys::area_info>(),
		)
	};
	let shared = unsafe { &*(area_info.address as *const server_read_only_memory) };
	assert_eq!(&shared.colors[..], be_interface_defs::default_colors());
	assert_eq!(
		shared.colormap.color_list[..],
		as_system_palette::system_color_map().color_list[..]
	);
	assert_eq!(shared.device_scale, 1.0);
	assert!(!shared.dark_mode);

	assert_eq!(
		server.desktops()[0].applications(),
		["application/x-vnd.test-client"]
	);

	// a request the server does not handle yet: B_ERROR, so the client
	// does not wait forever
	let mut link = LinkSender::new(app_port);
	link.start_message(be_proto::AS_GET_WINDOW_LIST, 0).unwrap();
	link.flush(None, true).unwrap();
	let mut reply = LinkReceiver::new(reply_port);
	assert_eq!(
		reply.get_next_message(Some(5_000_000)).unwrap(),
		libroot_sys::B_ERROR
	);

	// the client quits as ~BApplication() does: B_QUIT_REQUESTED
	link.start_message(i32::from_be_bytes(*b"_QRQ"), 0).unwrap();
	link.flush(None, false).unwrap();
	wait_until(|| server.desktops()[0].applications().is_empty());
	server.quit_desktops();
}

#[test]
fn several_applications() {
	let mut server = AppServer::new(0);
	let desktop_port = server.get_desktop(1000, 1, None, 0).unwrap();
	let ports: Vec<i32> = (0..5)
		.map(|i| {
			let reply_port = create_port(CLIENT_TEAM);
			create_app(
				desktop_port,
				reply_port,
				format!("application/x-vnd.test-{i}").as_bytes(),
			)
			.unwrap()
			.0
		})
		.collect();
	assert_eq!(server.desktops()[0].applications().len(), 5);
	for port in &ports[..3] {
		let mut link = LinkSender::new(*port);
		link.start_message(i32::from_be_bytes(*b"_QRQ"), 0).unwrap();
		link.flush(None, false).unwrap();
	}
	wait_until(|| server.desktops()[0].applications().len() == 2);
	server.quit_desktops();
	assert_eq!(signature_leaf("application/x-vnd.test-0"), "x-vnd.test-0");
	assert_eq!(signature_leaf("short"), "");
}
