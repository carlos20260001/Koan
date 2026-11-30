//! libbe's messaging code over a fake kernel, for testing the binding
//! crates on the build host.
//!
//! Linking this crate puts libbe's own LinkSender.cpp, LinkReceiver.cpp,
//! Message.cpp, Messenger.cpp and Region.cpp (and what they need) into the
//! binary, where
//! on a target libbe.so would be, over an in-memory kernel: ports and areas
//! of one process that plays every team. Calls that libbe makes but these
//! tests never reach abort with a message (harness/stubs.cpp).
//!
//! No C++ source corresponds to this crate.

use libroot_sys::{port_cap_in, port_id, team_id};

extern "C" {
	fn be_host_create_port(team: team_id) -> port_id;
	fn be_host_take(
		port: port_id,
		code: *mut i32,
		buffer: *mut u8,
		size: *mut usize,
		caps: *mut port_cap_in,
		cap_count: *mut usize,
	) -> isize;
	fn be_host_area_count() -> i32;
}

/// The team the test process is, to the fake kernel.
pub const OWN_TEAM: team_id = 1;

/// A port owned by `team`.
pub fn create_port(team: team_id) -> port_id {
	unsafe { be_host_create_port(team) }
}

/// One message as it sits in a port.
#[derive(Debug, Clone)]
pub struct PortMessage {
	pub code: i32,
	pub data: Vec<u8>,
	pub caps: Vec<port_cap_in>,
}

/// Takes the next message off `port`, if there is one.
pub fn take(port: port_id) -> Option<PortMessage> {
	let mut code = 0;
	let mut data = vec![0u8; 1 << 17];
	let mut size = data.len();
	let mut caps = vec![port_cap_in::default(); 64];
	let mut cap_count = caps.len();
	let result = unsafe {
		be_host_take(
			port,
			&mut code,
			data.as_mut_ptr(),
			&mut size,
			caps.as_mut_ptr(),
			&mut cap_count,
		)
	};
	if result < 0 {
		return None;
	}
	data.truncate(size);
	caps.truncate(cap_count);
	Some(PortMessage { code, data, caps })
}

/// How many areas exist, to check none are left behind.
pub fn area_count() -> usize {
	unsafe { be_host_area_count() as usize }
}
