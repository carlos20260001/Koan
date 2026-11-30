//! be-message: libbe's BMessage through the bindings.

use be_host::{create_port, take};
use be_message::{types::*, Message, Messenger};
use be_status::Error;
use be_wire::{rgb_color, BPoint};

#[test]
fn typed_fields() {
	let mut m = Message::new(u32::from_be_bytes(*b"_MMV"));
	m.add_int32("buttons", 1).unwrap();
	m.add_int32("buttons", 2).unwrap();
	m.add_int64("when", 123_456_789).unwrap();
	m.add_point("where", BPoint { x: 1.5, y: 2.5 }).unwrap();
	m.add_bool("be:transit", true).unwrap();
	m.add_color(
		"color",
		rgb_color {
			red: 1,
			green: 2,
			blue: 3,
			alpha: 4,
		},
	)
	.unwrap();
	m.add_string("name", "Tracker").unwrap();
	m.add_string("name", "").unwrap();
	m.add_pointer("ptr", 0xdead_beef).unwrap();
	m.add_messenger("target", Messenger::new(3, 40, 12))
		.unwrap();

	assert_eq!(m.find_int32("buttons", 1).unwrap(), 2);
	assert_eq!(m.find_int64("when", 0).unwrap(), 123_456_789);
	assert_eq!(m.find_point("where", 0).unwrap(), BPoint { x: 1.5, y: 2.5 });
	assert!(m.find_bool("be:transit", 0).unwrap());
	assert_eq!(m.find_string("name", 0).unwrap(), b"Tracker");
	assert_eq!(m.find_string("name", 1).unwrap(), b"");
	assert_eq!(m.find_pointer("ptr", 0).unwrap(), 0xdead_beef);
	assert_eq!(
		m.find_messenger("target", 0).unwrap(),
		Messenger::new(3, 40, 12)
	);

	assert_eq!(m.find_int32("name", 0), Err(Error::BAD_TYPE));
	assert_eq!(m.find_int32("missing", 0), Err(Error::NAME_NOT_FOUND));
	assert_eq!(m.find_int32("buttons", 2), Err(Error::BAD_INDEX));
	assert_eq!(m.add_int64("buttons", 1), Err(Error::BAD_TYPE));

	m.replace_string("name", 0, "a longer name").unwrap();
	assert_eq!(m.find_string("name", 0).unwrap(), b"a longer name");
	m.remove_data("buttons", 0).unwrap();
	assert_eq!(m.find_int32("buttons", 0).unwrap(), 2);
	m.remove_name("where").unwrap();
	assert!(!m.has_data("where", B_ANY_TYPE, 0));

	let info = m.get_info("name").unwrap();
	assert_eq!(
		(info.type_code, info.count, info.fixed_size),
		(B_STRING_TYPE, 2, false)
	);
	assert_eq!(m.count_names(B_INT32_TYPE), 1);
	let names: Vec<String> = m.fields().into_iter().map(|f| f.name).collect();
	assert_eq!(
		names,
		[
			"buttons",
			"when",
			"be:transit",
			"color",
			"name",
			"ptr",
			"target"
		]
	);
}

#[test]
fn flatten_and_nested() {
	let mut inner = Message::new(7);
	inner.add_float("f", 0.25).unwrap();
	let mut m = Message::new(8);
	m.add_message("inner", &inner).unwrap();
	m.add_string("s", "x").unwrap();

	let flat = m.flatten();
	assert_eq!(flat.len(), m.flattened_size());
	let back = Message::unflatten(&flat).unwrap();
	assert_eq!(back.what(), 8);
	assert_eq!(back.flatten(), flat);
	assert_eq!(
		back.find_message("inner", 0)
			.unwrap()
			.find_float("f", 0)
			.unwrap(),
		0.25
	);

	// a buffer shorter than its header says is refused, not read past
	assert!(Message::unflatten(&flat[..flat.len() - 1]).is_err());
	assert!(Message::unflatten(&flat[..10]).is_err());
	assert_eq!(header_size(), be_message::header_size());
}

fn header_size() -> usize {
	core::mem::size_of::<be_message::MessageHeader>()
}

#[test]
fn sending_to_a_port() {
	let port = create_port(42);
	let reply_port = create_port(9);
	let mut m = Message::new(u32::from_be_bytes(*b"_MDN"));
	m.add_point("where", BPoint { x: 3.0, y: 4.0 }).unwrap();
	m.send(port, 42, 17, None, true, Messenger::new(9, reply_port, 5))
		.unwrap();

	let raw = take(port).unwrap();
	assert_eq!(raw.code, i32::from_be_bytes(*b"pjpp"));
	let got = Message::unflatten(&raw.data).unwrap();
	assert_eq!(got.target(), 17);
	assert!(got.was_delivered());
	assert!(got.is_source_waiting());
	assert_eq!(got.reply_to(), Messenger::new(9, reply_port, 5));
	assert_eq!(
		got.find_point("where", 0).unwrap(),
		BPoint { x: 3.0, y: 4.0 }
	);
	// what a receiver does with a message it will not answer: mark it
	// answered, or deleting it sends B_NO_REPLY
	let mut got = got;
	let mut none = Message::new(u32::from_be_bytes(*b"NRPL"));
	got.send_reply(&mut none, Messenger::default(), Some(0))
		.unwrap();
	assert!(take(reply_port).is_some());
}

#[test]
fn large_messages_go_through_an_area() {
	let port = create_port(be_host::OWN_TEAM);
	let areas = be_host::area_count();
	let blob: Vec<u8> = (0..60_000u32).map(|i| (i % 253) as u8).collect();
	{
		let mut m = Message::new(1);
		m.add_data("blob", B_RAW_TYPE, &blob, false).unwrap();
		m.send(
			port,
			be_host::OWN_TEAM,
			3,
			None,
			false,
			Messenger::default(),
		)
		.unwrap();

		let raw = take(port).unwrap();
		assert_eq!(
			raw.data.len(),
			header_size(),
			"only the header goes through the port"
		);
		let got = Message::unflatten(&raw.data).unwrap();
		assert_eq!(got.find_data("blob", B_RAW_TYPE, 0).unwrap(), &blob[..]);
	}
	assert_eq!(be_host::area_count(), areas, "areas left behind");
}
