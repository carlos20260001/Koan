//! The client side of `desktop_server`: finds the server by its signature
//! through the roster, as libbe's `get_desktop()` finds app_server, sends
//! `AS_GET_DESKTOP` and prints the reply. For a target (needs `link`):
//!
//!     desktop_client [signature] [version]

use be_message::Message;
use be_messenger::Messenger;

extern "C" {
	#[link_name = "getuid"]
	fn libc_getuid() -> u32;
}

fn main() {
	let mut args = std::env::args().skip(1);
	let signature = args
		.next()
		.unwrap_or_else(|| "application/x-vnd.vos-rust-desktop-test".into());
	let version: i32 = args
		.next()
		.map_or(be_proto::wire::AS_PROTOCOL_VERSION as i32, |v| {
			v.parse().unwrap()
		});

	let server = match Messenger::for_signature(&signature, -1) {
		Ok(server) => server,
		Err(error) => {
			eprintln!("desktop_client: no {signature}: {error}");
			std::process::exit(1);
		}
	};
	println!("found {signature}: {:?}", server.target());

	let mut request = Message::new(be_proto::AS_GET_DESKTOP as u32);
	request
		.add_int32("user", unsafe { libc_getuid() } as i32)
		.unwrap();
	request.add_int32("version", version).unwrap();
	match server.send_and_wait(&mut request, None, Some(5_000_000)) {
		Ok(reply) => println!(
			"reply what={} port={:?}",
			reply.what() as i32,
			reply.find_int32("port", 0)
		),
		Err(error) => {
			eprintln!("desktop_client: AS_GET_DESKTOP failed: {error}");
			std::process::exit(1);
		}
	}
}
