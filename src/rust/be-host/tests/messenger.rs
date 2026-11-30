//! be-messenger: libbe's BMessenger through the bindings.

use be_host::{create_port, take};
use be_message::{Message, Target};
use be_messenger::Messenger;

#[test]
fn targets() {
	let port = create_port(42);
	let m = Messenger::from_target(Target::new(42, port, 7));
	assert_eq!(m.target(), Target::new(42, port, 7));
	assert_eq!(m.team(), 42);
	assert!(m.is_valid());
	assert_eq!(m.clone(), m);
	assert!(!Messenger::new().is_valid());
	assert!(!Messenger::from_target(Target::new(42, 999_999, 7)).is_valid());
}

#[test]
fn send_without_waiting() {
	let port = create_port(42);
	let reply_port = create_port(9);
	let target = Messenger::from_target(Target::new(42, port, 7));
	let reply_to = Messenger::from_target(Target::new(9, reply_port, 3));

	let mut message = Message::new(u32::from_be_bytes(*b"_PNG"));
	message.add_int32("n", 5).unwrap();
	target.send(&mut message, Some(&reply_to), None).unwrap();

	let raw = take(port).unwrap();
	let got = Message::unflatten(&raw.data).unwrap();
	assert_eq!(got.target(), 7);
	assert_eq!(got.reply_to(), Target::new(9, reply_port, 3));
	assert_eq!(got.find_int32("n", 0).unwrap(), 5);
	assert!(!got.is_source_waiting());
}

/// Reads one message from `port` the way a looper would, and answers it.
fn answer_one(port: i32, answer: i32) {
	let mut buffer = vec![0u8; 65536];
	let mut code = 0;
	let size = unsafe {
		libroot_sys::read_port(port, &mut code, buffer.as_mut_ptr().cast(), buffer.len())
	};
	assert!(size > 0, "read_port: {size}");
	let mut request = Message::unflatten(&buffer[..size as usize]).unwrap();
	assert!(request.is_source_waiting());
	let mut reply = Message::new(u32::from_be_bytes(*b"RPLY"));
	reply
		.add_int32(
			"answer",
			answer + request.find_int32("question", 0).unwrap(),
		)
		.unwrap();
	request
		.send_reply(&mut reply, Target::default(), None)
		.unwrap();
}

#[test]
fn send_and_wait_for_the_reply() {
	let port = create_port(42);
	let responder = std::thread::spawn(move || answer_one(port, 40));

	let target = Messenger::from_target(Target::new(42, port, 7));
	let mut question = Message::new(u32::from_be_bytes(*b"ASK!"));
	question.add_int32("question", 2).unwrap();
	let reply = target
		.send_and_wait(&mut question, None, Some(5_000_000))
		.unwrap();
	responder.join().unwrap();

	assert_eq!(reply.what(), u32::from_be_bytes(*b"RPLY"));
	assert!(reply.is_reply());
	assert_eq!(reply.find_int32("answer", 0).unwrap(), 42);
}

#[test]
fn waiting_times_out() {
	let port = create_port(42);
	let target = Messenger::from_target(Target::new(42, port, 7));
	let mut question = Message::new(1);
	let error = target
		.send_and_wait(&mut question, None, Some(50_000))
		.unwrap_err();
	assert_eq!(error, be_status::Error::TIMED_OUT);
}
