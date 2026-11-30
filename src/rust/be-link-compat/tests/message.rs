//! be-message against libbe's Message.cpp.
//!
//! The same edits run on a C++ BMessage and a Rust Message: every call
//! returns the same status, and after every call both flatten to the same
//! bytes and answer the same queries. Then each side unflattens the other's
//! bytes, both reject the same corrupted buffers, and messages sent to a
//! port are the same port messages.

use be_kernel::*;
use be_link_compat as _;
use be_message::{types::*, Message, Messenger, PORT_MESSAGE_CODE};
use libroot_sys::B_OK;
use std::ffi::{c_char, c_void, CString};

type CMsg = *mut c_void;

extern "C" {
	fn compat_create_port(team: team_id) -> port_id;
	fn compat_take(
		port: port_id,
		code: *mut i32,
		buffer: *mut u8,
		size: *mut usize,
		caps: *mut port_cap_in,
		cap_count: *mut usize,
	) -> isize;
	fn compat_area_count() -> i32;

	fn compat_sizeof_bmessage_header() -> usize;
	fn compat_sizeof_field_header() -> usize;
	fn compat_sizeof_messenger() -> usize;
	fn compat_port_message_code() -> i32;

	fn compat_msg_new(what: u32) -> CMsg;
	fn compat_msg_delete(m: CMsg);
	fn compat_msg_set_what(m: CMsg, what: u32);
	fn compat_msg_add_data(
		m: CMsg,
		name: *const c_char,
		t: u32,
		data: *const u8,
		size: isize,
		fixed: bool,
	) -> status_t;
	fn compat_msg_find_data(
		m: CMsg,
		name: *const c_char,
		t: u32,
		index: i32,
		data: *mut *const u8,
		size: *mut isize,
	) -> status_t;
	fn compat_msg_replace_data(
		m: CMsg,
		name: *const c_char,
		t: u32,
		index: i32,
		data: *const u8,
		size: isize,
	) -> status_t;
	fn compat_msg_set_data(
		m: CMsg,
		name: *const c_char,
		t: u32,
		data: *const u8,
		size: isize,
		fixed: bool,
	) -> status_t;
	fn compat_msg_remove_data(m: CMsg, name: *const c_char, index: i32) -> status_t;
	fn compat_msg_remove_name(m: CMsg, name: *const c_char) -> status_t;
	fn compat_msg_make_empty(m: CMsg) -> status_t;
	fn compat_msg_has_data(m: CMsg, name: *const c_char, t: u32, index: i32) -> bool;
	fn compat_msg_count_names(m: CMsg, t: u32) -> i32;
	fn compat_msg_get_info_at(
		m: CMsg,
		t: u32,
		index: i32,
		name: *mut c_char,
		capacity: usize,
		found_type: *mut u32,
		count: *mut i32,
	) -> status_t;
	fn compat_msg_get_info(
		m: CMsg,
		name: *const c_char,
		t: *mut u32,
		count: *mut i32,
		fixed: *mut bool,
	) -> status_t;
	fn compat_msg_add_message(m: CMsg, name: *const c_char, other: CMsg) -> status_t;
	fn compat_msg_add_messenger(
		m: CMsg,
		name: *const c_char,
		team: team_id,
		port: port_id,
		token: i32,
	) -> status_t;
	fn compat_msg_flattened_size(m: CMsg) -> isize;
	fn compat_msg_flatten(m: CMsg, buffer: *mut u8, size: isize) -> status_t;
	fn compat_msg_forget_reply(m: CMsg);
	fn compat_msg_unflatten(m: CMsg, buffer: *const u8) -> status_t;
	fn compat_msg_send(
		m: CMsg,
		port: port_id,
		owner: team_id,
		token: i32,
		reply_required: bool,
		reply_team: team_id,
		reply_port: port_id,
		reply_token: i32,
	) -> status_t;
}

fn code(r: be_kernel::Result<()>) -> status_t {
	be_kernel::code_of(r)
}

fn c(name: &str) -> CString {
	CString::new(name).unwrap()
}

/// A C++ BMessage, deleted with the value.
struct Cpp(CMsg);

impl Cpp {
	fn new(what: u32) -> Self {
		Cpp(unsafe { compat_msg_new(what) })
	}

	fn flatten(&self) -> Vec<u8> {
		unsafe {
			let size = compat_msg_flattened_size(self.0);
			let mut out = vec![0u8; size as usize];
			assert_eq!(compat_msg_flatten(self.0, out.as_mut_ptr(), size), B_OK);
			out
		}
	}
}

impl Drop for Cpp {
	fn drop(&mut self) {
		unsafe {
			compat_msg_forget_reply(self.0);
			compat_msg_delete(self.0)
		}
	}
}

// #pragma mark - scripts

#[derive(Debug, Clone)]
enum Op {
	Add(String, u32, Vec<u8>, bool),
	Replace(String, u32, i32, Vec<u8>),
	Set(String, u32, Vec<u8>, bool),
	RemoveData(String, i32),
	RemoveName(String),
	MakeEmpty,
	What(u32),
	AddMessage(String, Vec<Op>),
	AddMessenger(String, team_id, port_id, i32),
}

fn build_cpp(script: &[Op], what: u32) -> (Cpp, Vec<status_t>) {
	let m = Cpp::new(what);
	let mut statuses = Vec::new();
	for op in script {
		let status = unsafe {
			match op {
				Op::Add(n, t, d, fixed) => compat_msg_add_data(
					m.0,
					c(n).as_ptr(),
					*t,
					d.as_ptr(),
					d.len() as isize,
					*fixed,
				),
				Op::Replace(n, t, i, d) => compat_msg_replace_data(
					m.0,
					c(n).as_ptr(),
					*t,
					*i,
					d.as_ptr(),
					d.len() as isize,
				),
				Op::Set(n, t, d, fixed) => compat_msg_set_data(
					m.0,
					c(n).as_ptr(),
					*t,
					d.as_ptr(),
					d.len() as isize,
					*fixed,
				),
				Op::RemoveData(n, i) => compat_msg_remove_data(m.0, c(n).as_ptr(), *i),
				Op::RemoveName(n) => compat_msg_remove_name(m.0, c(n).as_ptr()),
				Op::MakeEmpty => compat_msg_make_empty(m.0),
				Op::What(w) => {
					compat_msg_set_what(m.0, *w);
					B_OK
				}
				Op::AddMessage(n, inner) => {
					let (other, _) = build_cpp(inner, 7);
					compat_msg_add_message(m.0, c(n).as_ptr(), other.0)
				}
				Op::AddMessenger(n, team, port, token) => {
					compat_msg_add_messenger(m.0, c(n).as_ptr(), *team, *port, *token)
				}
			}
		};
		statuses.push(status);
	}
	(m, statuses)
}

fn apply_rust(m: &mut Message, op: &Op) -> status_t {
	match op {
		Op::Add(n, t, d, fixed) => code(m.add_data(n, *t, d, *fixed)),
		Op::Replace(n, t, i, d) => code(m.replace_data(n, *t, *i, d)),
		Op::Set(n, t, d, fixed) => code(m.set_data(n, *t, d, *fixed)),
		Op::RemoveData(n, i) => code(m.remove_data(n, *i)),
		Op::RemoveName(n) => code(m.remove_name(n)),
		Op::MakeEmpty => {
			m.make_empty();
			B_OK
		}
		Op::What(w) => {
			m.what = *w;
			B_OK
		}
		Op::AddMessage(n, inner) => {
			let (other, _) = build_rust(inner, 7);
			code(m.add_message(n, &other))
		}
		Op::AddMessenger(n, team, port, token) => {
			code(m.add_messenger(n, Messenger::new(*team, *port, *token)))
		}
	}
}

fn build_rust(script: &[Op], what: u32) -> (Message, Vec<status_t>) {
	let mut m = Message::new(what);
	let statuses = script.iter().map(|op| apply_rust(&mut m, op)).collect();
	(m, statuses)
}

const NAMES: &[&str] = &[
	"a",
	"b",
	"be:pos",
	"when",
	"modifiers",
	"",
	"x\u{e9}",
	"buttons",
	"_x",
	"wide name of a field",
];
const TYPES: &[u32] = &[
	B_INT32_TYPE,
	B_STRING_TYPE,
	B_POINT_TYPE,
	B_RAW_TYPE,
	B_BOOL_TYPE,
	B_INT64_TYPE,
];

/// Every query both sides answer, compared.
fn same_answers(cpp: &Cpp, rust: &Message, rng: &mut Rng) {
	unsafe {
		for &t in TYPES.iter().chain([&B_ANY_TYPE]) {
			assert_eq!(
				compat_msg_count_names(cpp.0, t) as usize,
				rust.count_names(t),
				"CountNames"
			);
			for index in -1..(rust.field_count() as i32 + 2) {
				let mut name = [0 as c_char; 256];
				let (mut ft, mut count) = (0u32, 0i32);
				let status = compat_msg_get_info_at(
					cpp.0,
					t,
					index,
					name.as_mut_ptr(),
					256,
					&mut ft,
					&mut count,
				);
				match rust.get_info_at(t, index) {
					Ok(info) => {
						assert_eq!(status, B_OK, "GetInfo({t:x}, {index})");
						let cname = std::ffi::CStr::from_ptr(name.as_ptr()).to_bytes();
						assert_eq!(cname, info.name.as_bytes());
						assert_eq!((ft, count as u32), (info.type_code, info.count));
					}
					Err(e) => assert_eq!(status, e.0, "GetInfo({t:x}, {index})"),
				}
			}
		}
		for _ in 0..12 {
			let n = NAMES[rng.below(NAMES.len() as u64) as usize];
			let t = if rng.below(3) == 0 {
				B_ANY_TYPE
			} else {
				TYPES[rng.below(TYPES.len() as u64) as usize]
			};
			let index = rng.below(5) as i32 - 1;
			let mut data: *const u8 = core::ptr::null();
			let mut size = 0isize;
			let status = compat_msg_find_data(cpp.0, c(n).as_ptr(), t, index, &mut data, &mut size);
			match rust.find_data(n, t, index) {
				Ok(bytes) => {
					assert_eq!(status, B_OK, "FindData({n}, {t:x}, {index})");
					assert_eq!(std::slice::from_raw_parts(data, size as usize), bytes);
				}
				Err(e) => assert_eq!(status, e.0, "FindData({n}, {t:x}, {index})"),
			}
			assert_eq!(
				compat_msg_has_data(cpp.0, c(n).as_ptr(), t, index),
				rust.has_data(n, t, index)
			);
			let (mut ft, mut count, mut fixed) = (0u32, 0i32, false);
			let status = compat_msg_get_info(cpp.0, c(n).as_ptr(), &mut ft, &mut count, &mut fixed);
			match rust.get_info(n) {
				Ok(info) => {
					assert_eq!(status, B_OK);
					assert_eq!(
						(ft, count as u32, fixed),
						(info.type_code, info.count, info.fixed_size)
					);
				}
				Err(e) => assert_eq!(status, e.0, "GetInfo({n})"),
			}
		}
	}
}

/// Runs `script` on both sides, step by step: same statuses, same bytes,
/// same answers. Returns the two messages.
fn check_script(script: &[Op], rng: &mut Rng) -> (Cpp, Message) {
	let cpp = Cpp::new(0x7465_7374);
	let mut rust = Message::new(0x7465_7374);
	for (i, op) in script.iter().enumerate() {
		let (one, _) = (cpp_apply(&cpp, op), ());
		let other = apply_rust(&mut rust, op);
		assert_eq!(one, other, "status of call {i}: {op:?}");
		let (c, r) = (cpp.flatten(), rust.flatten());
		if c != r {
			let at = c
				.iter()
				.zip(&r)
				.position(|(a, b)| a != b)
				.unwrap_or(c.len().min(r.len()));
			panic!("flattened bytes differ after call {i} ({op:?}) at byte {at}: C++ {} bytes, Rust {}", c.len(), r.len());
		}
		same_answers(&cpp, &rust, rng);
	}
	(cpp, rust)
}

fn cpp_apply(cpp: &Cpp, op: &Op) -> status_t {
	// build_cpp over a one-op script, on this message
	unsafe {
		match op {
			Op::Add(n, t, d, fixed) => compat_msg_add_data(
				cpp.0,
				c(n).as_ptr(),
				*t,
				d.as_ptr(),
				d.len() as isize,
				*fixed,
			),
			Op::Replace(n, t, i, d) => {
				compat_msg_replace_data(cpp.0, c(n).as_ptr(), *t, *i, d.as_ptr(), d.len() as isize)
			}
			Op::Set(n, t, d, fixed) => compat_msg_set_data(
				cpp.0,
				c(n).as_ptr(),
				*t,
				d.as_ptr(),
				d.len() as isize,
				*fixed,
			),
			Op::RemoveData(n, i) => compat_msg_remove_data(cpp.0, c(n).as_ptr(), *i),
			Op::RemoveName(n) => compat_msg_remove_name(cpp.0, c(n).as_ptr()),
			Op::MakeEmpty => compat_msg_make_empty(cpp.0),
			Op::What(w) => {
				compat_msg_set_what(cpp.0, *w);
				B_OK
			}
			Op::AddMessage(n, inner) => {
				let (other, _) = build_cpp(inner, 7);
				compat_msg_add_message(cpp.0, c(n).as_ptr(), other.0)
			}
			Op::AddMessenger(n, team, port, token) => {
				compat_msg_add_messenger(cpp.0, c(n).as_ptr(), *team, *port, *token)
			}
		}
	}
}

/// Each side unflattens the other's bytes and flattens them back unchanged.
fn cross_unflatten(cpp: &Cpp, rust: &Message) {
	let bytes = cpp.flatten();
	let back = Message::unflatten(&bytes).expect("Rust unflattens C++ bytes");
	assert_eq!(back.flatten(), bytes);

	let bytes = rust.flatten();
	let other = Cpp::new(0);
	assert_eq!(
		unsafe { compat_msg_unflatten(other.0, bytes.as_ptr()) },
		B_OK
	);
	assert_eq!(other.flatten(), bytes);
}

// #pragma mark - tests

#[test]
fn layouts_match_the_cpp_ones() {
	unsafe {
		assert_eq!(
			compat_sizeof_bmessage_header(),
			be_message::MESSAGE_HEADER_SIZE
		);
		assert_eq!(compat_sizeof_field_header(), be_message::FIELD_HEADER_SIZE);
		assert_eq!(compat_sizeof_messenger(), core::mem::size_of::<Messenger>());
		assert_eq!(compat_port_message_code(), PORT_MESSAGE_CODE);
	}
	let empty = Cpp::new(0x1234);
	assert_eq!(empty.flatten(), Message::new(0x1234).flatten());
}

#[test]
fn typed_fields() {
	let mut rng = Rng(1);
	let i32b = |v: i32| v.to_ne_bytes().to_vec();
	let string = |s: &str| {
		let mut v = s.as_bytes().to_vec();
		v.push(0);
		v
	};
	let script = vec![
		Op::Add("be:transit".into(), B_INT32_TYPE, i32b(1), true),
		Op::Add(
			"when".into(),
			B_INT64_TYPE,
			123456789i64.to_ne_bytes().to_vec(),
			true,
		),
		Op::Add(
			"where".into(),
			B_POINT_TYPE,
			[1.5f32.to_ne_bytes(), 2.5f32.to_ne_bytes()].concat(),
			true,
		),
		Op::Add("buttons".into(), B_INT32_TYPE, i32b(1), true),
		Op::Add("buttons".into(), B_INT32_TYPE, i32b(2), true),
		Op::Add("name".into(), B_STRING_TYPE, string("Tracker"), false),
		Op::Add("name".into(), B_STRING_TYPE, string(""), false),
		Op::Add("bool".into(), B_BOOL_TYPE, vec![1], true),
		Op::AddMessenger("target".into(), 3, 40, 12),
		Op::AddMessage(
			"nested".into(),
			vec![Op::Add("in".into(), B_INT32_TYPE, i32b(9), true)],
		),
		Op::What(u32::from_be_bytes(*b"_MMV")),
		// a fixed field with another size, a field with another type
		Op::Add("buttons".into(), B_INT32_TYPE, vec![1, 2], true),
		Op::Add("buttons".into(), B_INT64_TYPE, vec![0; 8], true),
		Op::Add("empty".into(), B_RAW_TYPE, vec![], false),
		Op::Replace(
			"name".into(),
			B_STRING_TYPE,
			0,
			string("a much longer application name"),
		),
		Op::Replace("name".into(), B_STRING_TYPE, 1, string("x")),
		Op::Replace("name".into(), B_STRING_TYPE, 2, string("x")),
		Op::Replace("buttons".into(), B_INT32_TYPE, 1, i32b(7)),
		Op::Replace("buttons".into(), B_INT32_TYPE, 1, vec![1]),
		Op::Set("buttons".into(), B_INT32_TYPE, i32b(3), true),
		Op::Set("fresh".into(), B_INT32_TYPE, i32b(4), true),
		Op::RemoveData("buttons".into(), 0),
		Op::RemoveData("buttons".into(), 5),
		Op::RemoveData("buttons".into(), -1),
		Op::RemoveData("when".into(), 0),
		Op::RemoveName("name".into()),
		Op::RemoveName("missing".into()),
		Op::Add(
			"when".into(),
			B_INT64_TYPE,
			1i64.to_ne_bytes().to_vec(),
			true,
		),
	];
	let (cpp, rust) = check_script(&script, &mut rng);
	cross_unflatten(&cpp, &rust);
}

#[test]
fn hash_chains_and_removal_order() {
	// Many fields over five hash slots, removed from the front, the
	// middle and the end, so the chains and next_field links are fixed up.
	let mut rng = Rng(2);
	let mut script = Vec::new();
	for i in 0..40i32 {
		script.push(Op::Add(
			format!("f{i}"),
			B_INT32_TYPE,
			i.to_ne_bytes().to_vec(),
			true,
		));
	}
	for i in [0, 39, 20, 21, 5, 33, 1, 2, 3] {
		script.push(Op::RemoveName(format!("f{i}")));
	}
	for i in 0..10 {
		script.push(Op::Add(
			format!("f{i}"),
			B_STRING_TYPE,
			b"again\0".to_vec(),
			false,
		));
	}
	let (cpp, rust) = check_script(&script, &mut rng);
	cross_unflatten(&cpp, &rust);
}

fn random_op(rng: &mut Rng, depth: u32) -> Op {
	let name = NAMES[rng.below(NAMES.len() as u64) as usize].to_string();
	let t = TYPES[rng.below(TYPES.len() as u64) as usize];
	let data = |rng: &mut Rng| -> Vec<u8> {
		let len = match rng.below(10) {
			0 => 0,
			1 => 1 + rng.below(3000) as usize,
			_ => [1, 4, 8, 16][rng.below(4) as usize],
		};
		(0..len).map(|_| rng.next() as u8).collect()
	};
	match rng.below(24) {
		0..=9 => {
			let d = data(rng);
			Op::Add(name, t, d, rng.below(4) != 0)
		}
		10..=12 => {
			let index = rng.below(5) as i32 - 1;
			Op::Replace(name, t, index, data(rng))
		}
		13 => {
			let d = data(rng);
			Op::Set(name, t, d, rng.below(2) == 0)
		}
		14..=16 => Op::RemoveData(name, rng.below(5) as i32 - 1),
		17 => Op::RemoveName(name),
		18 if rng.below(10) == 0 => Op::MakeEmpty,
		19 => Op::What(rng.next() as u32),
		20 if depth < 2 => {
			let n = rng.below(6);
			Op::AddMessage(name, (0..n).map(|_| random_op(rng, depth + 1)).collect())
		}
		21 => Op::AddMessenger(
			name,
			rng.below(10) as i32,
			rng.below(100) as i32,
			rng.below(50) as i32 - 2,
		),
		_ => Op::Add(
			name,
			B_INT32_TYPE,
			(rng.next() as i32).to_ne_bytes().to_vec(),
			true,
		),
	}
}

#[test]
fn random_scripts() {
	let mut rng = Rng(0x00be_aa55_1234_5678);
	let (mut calls, mut worked, mut fields) = (0usize, 0usize, 0usize);
	for round in 0..200 {
		let script: Vec<Op> = (0..rng.below(120))
			.map(|_| random_op(&mut rng, 0))
			.collect();
		let seed = rng.next();
		let result = std::panic::catch_unwind(|| {
			let mut rng = Rng(seed | 1);
			let (cpp, rust) = check_script(&script, &mut rng);
			cross_unflatten(&cpp, &rust);
			rust.field_count()
		});
		if let Ok(count) = &result {
			let (_, statuses) = build_rust(&script, 0);
			calls += statuses.len();
			worked += statuses.iter().filter(|&&s| s == B_OK).count();
			fields += count;
		}
		if let Err(error) = result {
			eprintln!("round {round} failed; script of {} calls", script.len());
			if std::env::var_os("COMPAT_DUMP").is_some() {
				for op in &script {
					eprintln!("  {op:?}");
				}
			}
			std::panic::resume_unwind(error);
		}
	}
	eprintln!("{calls} calls, {worked} succeeded; {fields} fields in the final messages");
	assert!(
		worked * 4 > calls,
		"too few calls succeed to exercise the code"
	);
	assert!(fields > 400, "the messages stay too small");
}

#[test]
fn corrupted_buffers_are_judged_alike() {
	// Bytes of a valid message with some changed: both sides accept or
	// reject them alike, and what they accept flattens back alike. The
	// header's data_size and field_count are left alone: the C++ code
	// trusts the buffer to hold what they claim.
	let mut rng = Rng(0x0c0f_fee0);
	let mut accepted = 0;
	for _ in 0..3000 {
		let script: Vec<Op> = (0..1 + rng.below(12))
			.map(|_| random_op(&mut rng, 1))
			.collect();
		let (base, _) = build_rust(&script, 1);
		let mut bytes = base.flatten();
		for _ in 0..1 + rng.below(4) {
			let mut at = rng.below(bytes.len() as u64) as usize;
			if (36..44).contains(&at) {
				at = 44 + rng.below(24) as usize;
			}
			bytes[at] = match rng.below(4) {
				0 => 0xff,
				1 => 0,
				_ => rng.next() as u8,
			};
		}
		// room for whatever the corrupted offsets make the C++ code read
		let mut padded = bytes.clone();
		padded.resize(bytes.len() + 4096, 0);

		let other = Cpp::new(0);
		let status = unsafe { compat_msg_unflatten(other.0, padded.as_ptr()) };
		match Message::unflatten(&bytes) {
			Ok(message) => {
				assert_eq!(status, B_OK, "C++ rejects what Rust accepts: {bytes:02x?}");
				assert_eq!(other.flatten(), message.flatten());
				accepted += 1;
			}
			Err(e) => assert_eq!(status, e.0, "different verdicts on {bytes:02x?}"),
		}
	}
	assert!(accepted > 300, "only {accepted} corrupted buffers accepted");
}

fn take(port: port_id) -> Option<(i32, Vec<u8>)> {
	let mut code = 0;
	let mut buffer = vec![0u8; 1 << 17];
	let mut size = buffer.len();
	let mut caps = [port_cap_in::default(); 4];
	let mut cap_count = caps.len();
	let r = unsafe {
		compat_take(
			port,
			&mut code,
			buffer.as_mut_ptr(),
			&mut size,
			caps.as_mut_ptr(),
			&mut cap_count,
		)
	};
	if r < 0 {
		return None;
	}
	assert_eq!(cap_count, 0);
	buffer.truncate(size);
	Some((code, buffer))
}

#[test]
fn sent_messages_match() {
	let script = vec![
		Op::Add("be:view_where".into(), B_POINT_TYPE, vec![0; 8], true),
		Op::Add("name".into(), B_STRING_TYPE, b"x\0".to_vec(), false),
	];
	let reply_port = unsafe { compat_create_port(9) };
	// valid reply address, invalid one, reply required or not
	for (reply_required, reply) in [
		(false, Messenger::new(9, reply_port, 5)),
		(true, Messenger::new(9, reply_port, -2)),
		(true, Messenger::default()),
		(false, Messenger::new(9, 99999, 1)),
	] {
		let (cpp_port, rust_port) = unsafe { (compat_create_port(42), compat_create_port(42)) };
		let (cpp, _) = build_cpp(&script, 0x6d6d6f76);
		let (mut rust, _) = build_rust(&script, 0x6d6d6f76);
		let status = unsafe {
			compat_msg_send(
				cpp.0,
				cpp_port,
				42,
				17,
				reply_required,
				reply.team,
				reply.port,
				reply.token,
			)
		};
		assert_eq!(status, B_OK);
		rust.send(
			&OsKernel,
			rust_port,
			42,
			17,
			None,
			reply_required,
			reply,
			Messenger::default(),
		)
		.unwrap();
		let (c, r) = (take(cpp_port).unwrap(), take(rust_port).unwrap());
		assert_eq!(c.0, PORT_MESSAGE_CODE);
		assert_eq!(
			c, r,
			"sent with reply_required {reply_required}, reply {reply:?}"
		);
	}
}

#[test]
fn large_messages_go_through_areas() {
	// The area ids differ, so each side reads what the other sent. The
	// port belongs to team 1, the harness's own, so that the C++ side can
	// map the area it is handed.
	let blob: Vec<u8> = (0..60_000u32).map(|i| (i % 253) as u8).collect();
	let script = vec![
		Op::Add("blob".into(), B_RAW_TYPE, blob, false),
		Op::Add("n".into(), B_INT32_TYPE, vec![1, 0, 0, 0], true),
	];
	let areas = unsafe { compat_area_count() };

	let port = unsafe { compat_create_port(1) };
	let (cpp, _) = build_cpp(&script, 5);
	assert_eq!(
		unsafe { compat_msg_send(cpp.0, port, 1, 3, false, -1, -1, -1) },
		B_OK
	);
	let (_, bytes) = take(port).unwrap();
	assert_eq!(bytes.len(), be_message::MESSAGE_HEADER_SIZE);
	let got = Message::unflatten_with(&bytes, &OsKernel).unwrap();
	let (want, _) = build_rust(&script, 5);
	assert_eq!(
		got.find_data("blob", B_RAW_TYPE, 0),
		want.find_data("blob", B_RAW_TYPE, 0)
	);
	assert_eq!(got.find_int32("n", 0), want.find_int32("n", 0));

	let (mut rust, _) = build_rust(&script, 5);
	rust.send(
		&OsKernel,
		port,
		1,
		3,
		None,
		false,
		Messenger::default(),
		Messenger::default(),
	)
	.unwrap();
	let (_, bytes) = take(port).unwrap();
	assert_eq!(bytes.len(), be_message::MESSAGE_HEADER_SIZE);
	{
		let other = Cpp::new(0);
		assert_eq!(
			unsafe { compat_msg_unflatten(other.0, bytes.as_ptr()) },
			B_OK
		);
		// The C++ message still names the area it reads from; be-message
		// copies out of it and does not.
		let mut flat = other.flatten();
		flat[20..24].copy_from_slice(&(-1i32).to_ne_bytes());
		let mut expected = got.flatten();
		expected[12..16].copy_from_slice(&flat[12..16]); // target
		expected[24..36].copy_from_slice(&flat[24..36]); // reply address
		expected[8..12].copy_from_slice(&flat[8..12]); // flags
		assert_eq!(flat, expected);
	}
	assert_eq!(unsafe { compat_area_count() }, areas, "areas left behind");
}

/// xorshift; no dependencies, same sequence on every run.
struct Rng(u64);

impl Rng {
	fn next(&mut self) -> u64 {
		self.0 ^= self.0 << 13;
		self.0 ^= self.0 >> 7;
		self.0 ^= self.0 << 17;
		self.0
	}

	fn below(&mut self, n: u64) -> u64 {
		self.next() % n
	}
}
