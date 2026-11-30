//! be-link against libbe's C++ LinkSender and LinkReceiver.
//!
//! The same scripts of calls run through the C++ sender and the Rust one,
//! each writing to its own port of the harness's fake kernel. Then:
//! - every call returns the same status on both sides,
//! - the port messages they write are the same bytes (and caps),
//! - the Rust receiver decodes what the C++ sender wrote, and the C++
//!   receiver decodes what the Rust sender wrote, back to the script's
//!   values.

use be_kernel::*;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_wire::*;
// Links the C++ harness built by this crate.
use be_link_compat as _;
use be_proto::wire as proto;
use libroot_sys::B_OK;

// #pragma mark - harness API

#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq)]
struct CompatStop {
	red: u8,
	green: u8,
	blue: u8,
	alpha: u8,
	offset: f32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq)]
struct CompatGradient {
	kind: i32,
	stop_count: i32,
	stops: [CompatStop; 16],
	params: [f32; 5],
}

#[allow(non_camel_case_types)]
enum CSender {}
#[allow(non_camel_case_types)]
enum CReceiver {}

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

	fn compat_sizeof_message_header() -> usize;
	fn compat_link_code() -> i32;
	fn compat_initial_buffer_size() -> usize;
	fn compat_max_buffer_size() -> usize;
	fn compat_sizeof_clipping_rect() -> usize;
	fn compat_sizeof_color_stop() -> usize;
	fn compat_sizeof_gradient_type() -> usize;
	fn compat_sizeof_port_cap_in() -> usize;
	fn compat_sizeof_port_cap_out() -> usize;

	fn compat_region(
		rects: *const clipping_rect,
		count: i32,
		bounds: *mut clipping_rect,
		out: *mut clipping_rect,
		capacity: i32,
	) -> i32;

	fn compat_sender_new(port: port_id) -> *mut CSender;
	fn compat_sender_delete(s: *mut CSender);
	fn compat_sender_start(s: *mut CSender, code: i32, min_size: usize) -> status_t;
	fn compat_sender_end(s: *mut CSender, needs_reply: bool) -> status_t;
	fn compat_sender_cancel(s: *mut CSender);
	fn compat_sender_flush(s: *mut CSender, timeout: bigtime_t, needs_reply: bool) -> status_t;
	fn compat_sender_attach(s: *mut CSender, data: *const u8, size: usize) -> status_t;
	fn compat_sender_attach_string(s: *mut CSender, string: *const u8, length: i32) -> status_t;
	fn compat_sender_attach_region(
		s: *mut CSender,
		rects: *const clipping_rect,
		count: i32,
	) -> status_t;
	fn compat_sender_attach_shape(
		s: *mut CSender,
		ops: *const u32,
		op_count: i32,
		points: *const BPoint,
		point_count: i32,
	) -> status_t;
	fn compat_sender_attach_gradient(s: *mut CSender, g: *const CompatGradient) -> status_t;
	fn compat_sender_attach_cap(s: *mut CSender, kind: u32, id: i32, offset: u32) -> status_t;

	fn compat_receiver_new(port: port_id) -> *mut CReceiver;
	fn compat_receiver_delete(r: *mut CReceiver);
	fn compat_receiver_next(r: *mut CReceiver, code: *mut i32, timeout: bigtime_t) -> status_t;
	fn compat_receiver_needs_reply(r: *mut CReceiver) -> bool;
	fn compat_receiver_has_messages(r: *mut CReceiver) -> bool;
	fn compat_receiver_read(r: *mut CReceiver, data: *mut u8, size: isize) -> status_t;
	fn compat_receiver_read_string(
		r: *mut CReceiver,
		buffer: *mut u8,
		capacity: usize,
		length: *mut usize,
	) -> status_t;
	fn compat_receiver_read_string_bstring(
		r: *mut CReceiver,
		buffer: *mut u8,
		capacity: usize,
		length: *mut usize,
	) -> status_t;
	fn compat_receiver_read_string_bounded(
		r: *mut CReceiver,
		buffer: *mut u8,
		size: usize,
	) -> status_t;
	fn compat_receiver_read_region(
		r: *mut CReceiver,
		bounds: *mut clipping_rect,
		rects: *mut clipping_rect,
		capacity: i32,
		count: *mut i32,
	) -> status_t;
	fn compat_receiver_read_shape(
		r: *mut CReceiver,
		ops: *mut u32,
		op_capacity: i32,
		op_count: *mut i32,
		points: *mut BPoint,
		point_capacity: i32,
		point_count: *mut i32,
	) -> status_t;
	fn compat_receiver_read_gradient(r: *mut CReceiver, g: *mut CompatGradient) -> status_t;
	fn compat_receiver_take_caps(
		r: *mut CReceiver,
		out: *mut port_cap_out,
		capacity: usize,
	) -> usize;
}

type RawMessage = (i32, Vec<u8>, Vec<(u32, i32, u32)>);

fn take_all(port: port_id) -> Vec<RawMessage> {
	let mut out = Vec::new();
	loop {
		let mut code = 0;
		let mut buffer = vec![0u8; 1 << 17];
		let mut size = buffer.len();
		let mut caps = [port_cap_in::default(); 64];
		let mut cap_count = caps.len();
		let result = unsafe {
			compat_take(
				port,
				&mut code,
				buffer.as_mut_ptr(),
				&mut size,
				caps.as_mut_ptr(),
				&mut cap_count,
			)
		};
		if result < 0 {
			assert_eq!(
				result as i32,
				libroot_sys::B_WOULD_BLOCK,
				"compat_take failed"
			);
			return out;
		}
		buffer.truncate(size);
		let caps = caps[..cap_count]
			.iter()
			.map(|c| (c.kind, c.vref_id_, c.buffer_offset))
			.collect();
		out.push((code, buffer, caps));
	}
}

fn new_port() -> port_id {
	unsafe { compat_create_port(42) }
}

// #pragma mark - scripts

fn rect(l: i32, t: i32, r: i32, b: i32) -> clipping_rect {
	clipping_rect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

fn pt(x: f32, y: f32) -> BPoint {
	BPoint { x, y }
}

#[derive(Debug, Clone)]
enum Op {
	Start {
		code: i32,
		min_size: usize,
	},
	End {
		reply: bool,
	},
	Cancel,
	Flush {
		reply: bool,
	},
	Int32(i32),
	Bytes(Vec<u8>),
	/// A string, and the C++ length argument (-1 for all of it).
	Str(Vec<u8>, i32),
	/// Rects that BRegion builds a region from.
	Region(Vec<clipping_rect>),
	Shape(Vec<u32>, Vec<BPoint>),
	Gradient(CompatGradient),
	Cap(u32, i32, u32),
}

/// The region BRegion makes of these rects, as be-link carries it.
fn region_of(rects: &[clipping_rect]) -> Region {
	let mut bounds = clipping_rect::default();
	let mut out = vec![clipping_rect::default(); 4096];
	let count = unsafe {
		compat_region(
			rects.as_ptr(),
			rects.len() as i32,
			&mut bounds,
			out.as_mut_ptr(),
			out.len() as i32,
		)
	};
	out.truncate(count as usize);
	Region { bounds, rects: out }
}

fn gradient_of(g: &CompatGradient) -> Gradient {
	let p = g.params;
	let kind = match g.kind as u32 {
		proto::BGradient_Type_TYPE_LINEAR => GradientKind::Linear {
			start: pt(p[0], p[1]),
			end: pt(p[2], p[3]),
		},
		proto::BGradient_Type_TYPE_RADIAL => GradientKind::Radial {
			center: pt(p[0], p[1]),
			radius: p[2],
		},
		proto::BGradient_Type_TYPE_RADIAL_FOCUS => GradientKind::RadialFocus {
			center: pt(p[0], p[1]),
			focal: pt(p[2], p[3]),
			radius: p[4],
		},
		proto::BGradient_Type_TYPE_DIAMOND => GradientKind::Diamond {
			center: pt(p[0], p[1]),
		},
		proto::BGradient_Type_TYPE_CONIC => GradientKind::Conic {
			center: pt(p[0], p[1]),
			angle: p[2],
		},
		_ => GradientKind::None,
	};
	let stops = g.stops[..g.stop_count as usize]
		.iter()
		.map(|s| {
			(
				rgb_color {
					red: s.red,
					green: s.green,
					blue: s.blue,
					alpha: s.alpha,
				},
				s.offset,
			)
		})
		.collect();
	Gradient { stops, kind }
}

fn run_cpp(port: port_id, script: &[Op]) -> Vec<status_t> {
	let s = unsafe { compat_sender_new(port) };
	let mut results = Vec::new();
	for op in script {
		let status = unsafe {
			match op {
				Op::Start { code, min_size } => compat_sender_start(s, *code, *min_size),
				Op::End { reply } => compat_sender_end(s, *reply),
				Op::Cancel => {
					compat_sender_cancel(s);
					B_OK
				}
				Op::Flush { reply } => compat_sender_flush(s, INFINITE_TIMEOUT, *reply),
				Op::Int32(v) => compat_sender_attach(s, v as *const i32 as *const u8, 4),
				Op::Bytes(b) => compat_sender_attach(s, b.as_ptr(), b.len()),
				Op::Str(string, length) => {
					let mut c = string.clone();
					c.push(0);
					compat_sender_attach_string(s, c.as_ptr(), *length)
				}
				Op::Region(rects) => {
					compat_sender_attach_region(s, rects.as_ptr(), rects.len() as i32)
				}
				Op::Shape(ops, points) => compat_sender_attach_shape(
					s,
					ops.as_ptr(),
					ops.len() as i32,
					points.as_ptr(),
					points.len() as i32,
				),
				Op::Gradient(g) => compat_sender_attach_gradient(s, g),
				Op::Cap(kind, id, offset) => compat_sender_attach_cap(s, *kind, *id, *offset),
			}
		};
		results.push(status);
	}
	unsafe { compat_sender_delete(s) };
	results
}

fn run_rust(port: port_id, script: &[Op]) -> Vec<status_t> {
	let mut s = LinkSender::new(OsKernel, port);
	let code = |r: be_kernel::Result<()>| match r {
		Ok(()) => B_OK,
		Err(Error(e)) => e,
	};
	script
		.iter()
		.map(|op| match op {
			Op::Start { code: c, min_size } => code(s.start_message(*c, *min_size)),
			Op::End { reply } => code(s.end_message(*reply)),
			Op::Cancel => {
				s.cancel_message();
				B_OK
			}
			Op::Flush { reply } => code(s.flush(None, *reply)),
			Op::Int32(v) => code(s.attach(v)),
			Op::Bytes(b) => code(s.attach_bytes(b)),
			Op::Str(string, length) => {
				let max = if *length < 0 {
					None
				} else {
					Some(*length as usize)
				};
				code(s.attach_string(string, max))
			}
			Op::Region(rects) => code(s.attach_region(&region_of(rects))),
			Op::Shape(ops, points) => code(s.attach_shape(&Shape {
				ops: ops.clone(),
				points: points.clone(),
			})),
			Op::Gradient(g) => code(s.attach_gradient(&gradient_of(g))),
			Op::Cap(kind, id, offset) => {
				s.attach_vref_cap(port_cap_in {
					kind: *kind,
					vref_id_: *id,
					buffer_offset: *offset,
					_pad: 0,
				});
				B_OK
			}
		})
		.collect()
}

/// What a receiver should find: the finished messages, their reply flag and
/// their attachments. Mirrors the sender's rules for scripts whose calls
/// all succeed.
fn expected_messages(script: &[Op]) -> Vec<(i32, bool, Vec<Op>)> {
	let mut done = Vec::new();
	let mut current: Option<(i32, Vec<Op>)> = None;
	for op in script {
		match op {
			Op::Start { code, .. } => {
				if let Some((c, items)) = current.take() {
					done.push((c, false, items));
				}
				current = Some((*code, Vec::new()));
			}
			Op::End { reply } | Op::Flush { reply } => {
				if let Some((c, items)) = current.take() {
					done.push((c, *reply, items));
				}
			}
			Op::Cancel => current = None,
			Op::Cap(..) => {}
			item => current.as_mut().unwrap().1.push(item.clone()),
		}
	}
	assert!(current.is_none(), "scripts end with a flush");
	done
}

fn expected_string(string: &[u8], length: i32) -> Vec<u8> {
	let max = string.iter().position(|&b| b == 0).unwrap_or(string.len());
	let n = if length < 0 {
		if max > 4096 {
			0
		} else {
			max
		}
	} else {
		(length as usize).min(max)
	};
	string[..n].to_vec()
}

fn check_rust_receiver(port: port_id, script: &[Op]) {
	let mut r = LinkReceiver::new(OsKernel, port);
	for (code, reply, items) in expected_messages(script) {
		assert_eq!(r.get_next_message(None).unwrap(), code);
		assert_eq!(r.needs_reply(), reply, "reply flag of {code}");
		for item in items {
			match item {
				Op::Int32(v) => assert_eq!(r.read::<i32>().unwrap(), v),
				Op::Bytes(b) => {
					let mut out = vec![0u8; b.len()];
					r.read_bytes(&mut out).unwrap();
					assert_eq!(out, b);
				}
				Op::Str(s, length) => {
					assert_eq!(r.read_string().unwrap(), expected_string(&s, length))
				}
				Op::Region(rects) => assert_eq!(r.read_region().unwrap(), region_of(&rects)),
				Op::Shape(ops, points) => {
					assert_eq!(r.read_shape().unwrap(), Shape { ops, points })
				}
				Op::Gradient(g) => {
					if g.kind as u32 == proto::BGradient_Type_TYPE_NONE {
						assert_eq!(r.read_gradient(), Err(Error::ERROR));
					} else {
						assert_eq!(r.read_gradient().unwrap(), gradient_of(&g));
					}
				}
				other => unreachable!("{other:?}"),
			}
		}
	}
	assert_eq!(r.get_next_message(None), Err(Error::WOULD_BLOCK));
}

fn check_cpp_receiver(port: port_id, script: &[Op]) {
	let r = unsafe { compat_receiver_new(port) };
	for (code, reply, items) in expected_messages(script) {
		let mut got = 0;
		assert_eq!(
			unsafe { compat_receiver_next(r, &mut got, INFINITE_TIMEOUT) },
			B_OK
		);
		assert_eq!(got, code);
		assert_eq!(unsafe { compat_receiver_needs_reply(r) }, reply);
		for item in items {
			unsafe {
				match item {
					Op::Int32(v) => {
						let mut out = 0i32;
						assert_eq!(
							compat_receiver_read(r, &mut out as *mut i32 as *mut u8, 4),
							B_OK
						);
						assert_eq!(out, v);
					}
					Op::Bytes(b) => {
						let mut out = vec![0u8; b.len()];
						assert_eq!(
							compat_receiver_read(r, out.as_mut_ptr(), out.len() as isize),
							B_OK
						);
						assert_eq!(out, b);
					}
					Op::Str(s, length) => {
						let mut out = vec![0u8; 8192];
						let mut n = 0;
						assert_eq!(
							compat_receiver_read_string(r, out.as_mut_ptr(), out.len(), &mut n),
							B_OK
						);
						out.truncate(n);
						assert_eq!(out, expected_string(&s, length));
					}
					Op::Region(rects) => {
						let want = region_of(&rects);
						let mut bounds = clipping_rect::default();
						let mut out = vec![clipping_rect::default(); 4096];
						let mut count = 0;
						assert_eq!(
							compat_receiver_read_region(
								r,
								&mut bounds,
								out.as_mut_ptr(),
								4096,
								&mut count
							),
							B_OK
						);
						out.truncate(count as usize);
						assert_eq!(out, want.rects);
						if !want.rects.is_empty() {
							assert_eq!(bounds, want.bounds);
						}
					}
					Op::Shape(ops, points) => {
						let mut o = vec![0u32; 1024];
						let mut p = vec![BPoint::default(); 1024];
						let (mut oc, mut pc) = (0, 0);
						assert_eq!(
							compat_receiver_read_shape(
								r,
								o.as_mut_ptr(),
								1024,
								&mut oc,
								p.as_mut_ptr(),
								1024,
								&mut pc
							),
							B_OK
						);
						o.truncate(oc as usize);
						p.truncate(pc as usize);
						assert_eq!((o, p), (ops, points));
					}
					Op::Gradient(g) => {
						let mut out = CompatGradient::default();
						let status = compat_receiver_read_gradient(r, &mut out);
						if g.kind as u32 == proto::BGradient_Type_TYPE_NONE {
							assert_eq!(status, libroot_sys::B_ERROR);
						} else {
							assert_eq!(status, B_OK);
							assert_eq!(gradient_of(&out), gradient_of(&g));
						}
					}
					other => unreachable!("{other:?}"),
				}
			}
		}
	}
	let mut code = 0;
	assert_eq!(
		unsafe { compat_receiver_next(r, &mut code, INFINITE_TIMEOUT) },
		libroot_sys::B_WOULD_BLOCK
	);
	unsafe { compat_receiver_delete(r) };
}

/// Runs `script` through both senders, compares statuses and bytes, and
/// returns the raw messages.
fn same_bytes(script: &[Op]) -> Vec<RawMessage> {
	same_bytes_and_status(script).0
}

fn same_bytes_and_status(script: &[Op]) -> (Vec<RawMessage>, Vec<status_t>) {
	let (cpp_port, rust_port) = (new_port(), new_port());
	let cpp_status = run_cpp(cpp_port, script);
	let rust_status = run_rust(rust_port, script);
	for (i, (c, r)) in cpp_status.iter().zip(&rust_status).enumerate() {
		assert_eq!(c, r, "status of call {i} ({:?})", script[i]);
	}
	let cpp = take_all(cpp_port);
	let rust = take_all(rust_port);
	assert_eq!(cpp.len(), rust.len(), "number of port messages");
	for (i, (c, r)) in cpp.iter().zip(&rust).enumerate() {
		assert_eq!(c.0, r.0, "code of port message {i}");
		assert_eq!(c.2, r.2, "caps of port message {i}");
		if c.1 != r.1 {
			let at =
				c.1.iter()
					.zip(&r.1)
					.position(|(a, b)| a != b)
					.unwrap_or(c.1.len().min(r.1.len()));
			let from = at.saturating_sub(16);
			eprintln!("C++  {:02x?}", &c.1[from..(at + 32).min(c.1.len())]);
			eprintln!("Rust {:02x?}", &r.1[from..(at + 32).min(r.1.len())]);
			panic!(
				"port message {i} differs at byte {at} (C++ {} bytes, Rust {} bytes)",
				c.1.len(),
				r.1.len()
			);
		}
	}
	(cpp, cpp_status)
}

/// The full check: same statuses and bytes, then each receiver reads the
/// other sender's messages.
fn check(script: &[Op]) {
	same_bytes(script);

	let port = new_port();
	run_cpp(port, script);
	check_rust_receiver(port, script);

	let port = new_port();
	run_rust(port, script);
	check_cpp_receiver(port, script);
}

// #pragma mark - tests

#[test]
fn layouts_match_the_cpp_ones() {
	unsafe {
		assert_eq!(
			compat_sizeof_message_header(),
			core::mem::size_of::<proto::message_header>()
		);
		assert_eq!(compat_link_code(), proto::kLinkCode);
		assert_eq!(compat_initial_buffer_size(), proto::kInitialBufferSize);
		assert_eq!(compat_max_buffer_size(), proto::kMaxBufferSize);
		assert_eq!(
			compat_sizeof_clipping_rect(),
			core::mem::size_of::<clipping_rect>()
		);
		assert_eq!(
			compat_sizeof_color_stop(),
			core::mem::size_of::<proto::BGradient_ColorStop>()
		);
		assert_eq!(
			compat_sizeof_gradient_type(),
			core::mem::size_of::<proto::BGradient_Type>()
		);
		assert_eq!(
			compat_sizeof_port_cap_in(),
			core::mem::size_of::<port_cap_in>()
		);
		assert_eq!(
			compat_sizeof_port_cap_out(),
			core::mem::size_of::<port_cap_out>()
		);
	}
}

#[test]
fn simple_messages() {
	check(&[
		Op::Start {
			code: be_proto::AS_CREATE_APP,
			min_size: 0,
		},
		Op::Int32(7),
		Op::Int32(-1),
		Op::Str(b"application/x-vnd.test".to_vec(), -1),
		Op::Start {
			code: be_proto::AS_GET_DESKTOP,
			min_size: 0,
		},
		Op::Flush { reply: true },
	]);
}

#[test]
fn strings() {
	check(&[
		Op::Start {
			code: 1,
			min_size: 0,
		},
		Op::Str(Vec::new(), -1),
		Op::Str(b"cut here\0not sent".to_vec(), -1),
		Op::Str(b"abcdef".to_vec(), 3),
		Op::Str(b"abc".to_vec(), 10),
		Op::Str(b"abc".to_vec(), 0),
		Op::Str(vec![b'x'; 4096], -1),
		// longer than kMaxStringSize: sent empty
		Op::Str(vec![b'y'; 4097], -1),
		// unless its length is given
		Op::Str(vec![b'z'; 5000], 5000),
		Op::Flush { reply: false },
	]);
}

#[test]
fn regions_shapes_gradients() {
	let stop = |r, o| CompatStop {
		red: r,
		green: 2,
		blue: 3,
		alpha: 255,
		offset: o,
	};
	let mut stops = [CompatStop::default(); 16];
	stops[0] = stop(10, 0.0);
	stops[1] = stop(20, 128.0);
	stops[2] = stop(30, 255.0);
	let gradient = |kind: u32, n, params| CompatGradient {
		kind: kind as i32,
		stop_count: n,
		stops,
		params,
	};
	check(&[
		Op::Start {
			code: be_proto::AS_VIEW_SET_CLIP_REGION,
			min_size: 0,
		},
		Op::Region(vec![]),
		Op::Region(vec![rect(0, 0, 10, 10)]),
		Op::Region(vec![
			rect(0, 0, 10, 10),
			rect(5, 5, 30, 20),
			rect(-4, 40, 2, 41),
		]),
		Op::Start {
			code: be_proto::AS_FILL_SHAPE,
			min_size: 0,
		},
		Op::Shape(vec![], vec![]),
		Op::Shape(
			vec![0x1000_0001, 0x2000_0003, 0x8000_0000],
			vec![pt(0.0, 0.0), pt(1.5, 2.5), pt(3.0, 4.0), pt(5.0, 6.0)],
		),
		Op::Start {
			code: be_proto::AS_FILL_RECT_GRADIENT,
			min_size: 0,
		},
		Op::Gradient(gradient(
			proto::BGradient_Type_TYPE_LINEAR,
			3,
			[0.0, 0.0, 100.0, 50.0, 0.0],
		)),
		Op::Gradient(gradient(
			proto::BGradient_Type_TYPE_RADIAL,
			2,
			[10.0, 20.0, 30.0, 0.0, 0.0],
		)),
		Op::Gradient(gradient(
			proto::BGradient_Type_TYPE_RADIAL_FOCUS,
			1,
			[10.0, 20.0, 5.0, 6.0, 30.0],
		)),
		Op::Gradient(gradient(
			proto::BGradient_Type_TYPE_DIAMOND,
			0,
			[7.0, 8.0, 0.0, 0.0, 0.0],
		)),
		Op::Gradient(gradient(
			proto::BGradient_Type_TYPE_CONIC,
			3,
			[7.0, 8.0, 90.0, 0.0, 0.0],
		)),
		Op::Gradient(gradient(proto::BGradient_Type_TYPE_NONE, 2, [0.0; 5])),
		Op::Flush { reply: false },
	]);
}

#[test]
fn end_cancel_and_reply_flags() {
	check(&[
		Op::Start {
			code: 1,
			min_size: 0,
		},
		Op::Int32(1),
		Op::End { reply: true },
		Op::Start {
			code: 2,
			min_size: 0,
		},
		Op::Int32(2),
		Op::Cancel,
		Op::Start {
			code: 3,
			min_size: 0,
		},
		Op::End { reply: false },
		Op::Flush { reply: true },
		Op::Start {
			code: 4,
			min_size: 100,
		},
		Op::Flush { reply: false },
	]);
}

#[test]
fn errors_match() {
	same_bytes(&[
		// attach before any start: B_NO_INIT, no lasting error
		Op::Int32(1),
		Op::Start {
			code: 1,
			min_size: 0,
		},
		// empty attach: B_BAD_VALUE, and the sender stays failed
		Op::Bytes(vec![]),
		Op::Int32(2),
		Op::Flush { reply: false },
		// until the next message starts
		Op::Start {
			code: 2,
			min_size: 0,
		},
		Op::Int32(3),
		Op::Flush { reply: false },
	]);
}

#[test]
fn caps_go_with_the_flush_they_precede() {
	check(&[
		Op::Start {
			code: 1,
			min_size: 0,
		},
		Op::Int32(1),
		Op::Cap(1, 500, 12),
		Op::Cap(1, 501, 16),
		Op::Flush { reply: false },
		Op::Start {
			code: 2,
			min_size: 0,
		},
		Op::Int32(2),
		Op::Flush { reply: false },
		Op::Start {
			code: 3,
			min_size: 0,
		},
		Op::Cap(1, 502, 0),
		Op::Cancel,
		Op::Start {
			code: 4,
			min_size: 0,
		},
		Op::Flush { reply: false },
	]);
	let port = new_port();
	run_rust(
		port,
		&[
			Op::Start {
				code: 1,
				min_size: 0,
			},
			Op::Int32(1),
			Op::Cap(1, 9, 12),
			Op::Flush { reply: false },
		],
	);
	let r = unsafe { compat_receiver_new(port) };
	let mut code = 0;
	assert_eq!(
		unsafe { compat_receiver_next(r, &mut code, INFINITE_TIMEOUT) },
		B_OK
	);
	let mut caps = [port_cap_out::default(); 4];
	assert_eq!(
		unsafe { compat_receiver_take_caps(r, caps.as_mut_ptr(), 4) },
		1
	);
	assert_eq!((caps[0].vref_id_, caps[0].buffer_offset), (9, 12));
	unsafe { compat_receiver_delete(r) };
}

#[test]
fn buffer_growth_and_watermark_flushes() {
	let mut script = vec![];
	// past the watermark: many small messages split over several writes
	for i in 0..300 {
		script.push(Op::Start {
			code: i,
			min_size: 0,
		});
		script.push(Op::Int32(i * 3));
	}
	// a message that outgrows the buffer while it is built
	script.push(Op::Start {
		code: 1000,
		min_size: 0,
	});
	for i in 0..40 {
		script.push(Op::Bytes(vec![i as u8; 997]));
	}
	// one that asks for its size up front
	script.push(Op::Start {
		code: 1001,
		min_size: 30_000,
	});
	script.push(Op::Bytes(vec![9; 30_000]));
	// and the largest that still fits the buffer
	script.push(Op::Start {
		code: 1002,
		min_size: 0,
	});
	script.push(Op::Bytes(vec![7; 65_536 - 12 - 1]));
	script.push(Op::Flush { reply: false });
	let messages = same_bytes(&script);
	assert!(
		messages.len() > 3,
		"watermark flushes: {} port messages",
		messages.len()
	);
	check(&script);
}

#[test]
fn large_attachments_through_areas() {
	let big: Vec<u8> = (0..200_000u32).map(|i| (i % 251) as u8).collect();
	let script = [
		Op::Start {
			code: 7,
			min_size: big.len(),
		},
		Op::Int32(1),
		Op::Bytes(big.clone()),
		Op::Int32(2),
		Op::Flush { reply: false },
	];
	let areas = unsafe { compat_area_count() };

	// The area ids differ, so compare the messages, not the bytes.
	let port = new_port();
	run_cpp(port, &script);
	check_rust_receiver(port, &script);

	let port = new_port();
	run_rust(port, &script);
	check_cpp_receiver(port, &script);

	assert_eq!(unsafe { compat_area_count() }, areas, "areas left behind");
}

#[test]
fn receivers_agree_on_malformed_input() {
	// A header whose size runs past the data: both receivers give B_ERROR
	// and drop the buffer.
	let mut bytes = Vec::new();
	bytes.extend_from_slice(&40i32.to_ne_bytes());
	bytes.extend_from_slice(&5u32.to_ne_bytes());
	bytes.extend_from_slice(&0u32.to_ne_bytes());
	bytes.extend_from_slice(&[0u8; 8]);
	let code = unsafe { compat_link_code() };

	let port = new_port();
	OsKernel.write_port(port, code, &bytes, &[], None);
	OsKernel.write_port(port, 0x1234, b"not a link message", &[], None);
	let mut r = LinkReceiver::new(OsKernel, port);
	assert_eq!(r.get_next_message(None), Err(Error::ERROR));
	// a port message with another code is skipped
	assert_eq!(r.get_next_message(None), Err(Error::WOULD_BLOCK));

	let port = new_port();
	OsKernel.write_port(port, code, &bytes, &[], None);
	OsKernel.write_port(port, 0x1234, b"not a link message", &[], None);
	let c = unsafe { compat_receiver_new(port) };
	let mut got = 0;
	assert_eq!(
		unsafe { compat_receiver_next(c, &mut got, INFINITE_TIMEOUT) },
		libroot_sys::B_ERROR
	);
	assert_eq!(
		unsafe { compat_receiver_next(c, &mut got, INFINITE_TIMEOUT) },
		libroot_sys::B_WOULD_BLOCK
	);
	unsafe { compat_receiver_delete(c) };
}

#[test]
fn string_reads_agree() {
	// The three C++ ReadString()s and the Rust ones, on the same message.
	let script = [
		Op::Start {
			code: 1,
			min_size: 0,
		},
		Op::Str(b"hello".to_vec(), -1),
		Op::Str(b"hello".to_vec(), -1),
		Op::Str(b"hello".to_vec(), -1),
		Op::Str(b"hello".to_vec(), -1),
		Op::Int32(-3),
		Op::Flush { reply: false },
	];
	let port = new_port();
	run_cpp(port, &script);
	let mut r = LinkReceiver::new(OsKernel, port);
	r.get_next_message(None).unwrap();
	assert_eq!(r.read_string_bounded(5), Err(Error::BUFFER_OVERFLOW));
	assert_eq!(r.read_string_bounded(6).unwrap(), b"hello");
	assert_eq!(r.read_string().unwrap(), b"hello");
	assert_eq!(r.read_string().unwrap(), b"hello");
	assert_eq!(r.read_string().unwrap(), b"hello");
	assert_eq!(r.read_string(), Err(Error::ERROR));
	assert_eq!(r.read::<i32>().unwrap(), -3);

	let port = new_port();
	run_rust(port, &script);
	let c = unsafe { compat_receiver_new(port) };
	let mut code = 0;
	let mut buffer = [0u8; 64];
	let mut n = 0;
	unsafe {
		assert_eq!(compat_receiver_next(c, &mut code, INFINITE_TIMEOUT), B_OK);
		assert_eq!(
			compat_receiver_read_string_bounded(c, buffer.as_mut_ptr(), 5),
			libroot_sys::B_BUFFER_OVERFLOW
		);
		assert_eq!(
			compat_receiver_read_string_bounded(c, buffer.as_mut_ptr(), 6),
			B_OK
		);
		assert_eq!(&buffer[..6], b"hello\0");
		assert_eq!(
			compat_receiver_read_string_bstring(c, buffer.as_mut_ptr(), 64, &mut n),
			B_OK
		);
		assert_eq!(&buffer[..n], b"hello");
		assert_eq!(
			compat_receiver_read_string(c, buffer.as_mut_ptr(), 64, &mut n),
			B_OK
		);
		assert_eq!(
			compat_receiver_read_string(c, buffer.as_mut_ptr(), 64, &mut n),
			B_OK
		);
		assert_eq!(
			compat_receiver_read_string(c, buffer.as_mut_ptr(), 64, &mut n),
			libroot_sys::B_ERROR
		);
		let mut v = 0i32;
		assert_eq!(
			compat_receiver_read(c, &mut v as *mut i32 as *mut u8, 4),
			B_OK
		);
		assert_eq!(v, -3);
		assert!(!compat_receiver_has_messages(c));
		compat_receiver_delete(c);
	}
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

fn random_script(rng: &mut Rng) -> Vec<Op> {
	let mut script = vec![Op::Start {
		code: rng.below(be_proto::AS_LAST_CODE as u64) as i32,
		min_size: 0,
	}];
	for _ in 0..rng.below(400) {
		let op = match rng.below(20) {
			0 => Op::Start {
				code: rng.below(be_proto::AS_LAST_CODE as u64) as i32,
				min_size: if rng.below(4) == 0 {
					rng.below(70_000) as usize
				} else {
					0
				},
			},
			1 => Op::End {
				reply: rng.below(2) == 0,
			},
			2 => Op::Flush {
				reply: rng.below(2) == 0,
			},
			3 => Op::Cancel,
			4 | 5 => {
				let limit = if rng.below(8) == 0 { 20_000 } else { 64 };
				let len = 1 + rng.below(limit);
				Op::Bytes((0..len).map(|_| rng.next() as u8).collect())
			}
			6 => {
				let limit = if rng.below(10) == 0 { 5000 } else { 40 };
				let len = rng.below(limit) as usize;
				let s: Vec<u8> = (0..len).map(|_| b'a' + rng.below(26) as u8).collect();
				let length = if rng.below(3) == 0 {
					rng.below(60) as i32
				} else {
					-1
				};
				Op::Str(s, length)
			}
			7 => Op::Region(
				(0..rng.below(12))
					.map(|_| {
						let (l, t) = (rng.below(200) as i32 - 50, rng.below(200) as i32 - 50);
						rect(l, t, l + rng.below(80) as i32, t + rng.below(80) as i32)
					})
					.collect(),
			),
			8 => {
				let ops: Vec<u32> = (0..rng.below(6)).map(|_| rng.next() as u32).collect();
				// A BShape without ops drops its points (Private::SetData()).
				let points = if ops.is_empty() { 0 } else { rng.below(10) };
				let points = (0..points)
					.map(|_| pt(rng.below(1000) as f32 / 4.0, rng.below(1000) as f32 / 8.0))
					.collect();
				Op::Shape(ops, points)
			}
			9 => {
				let mut stops = [CompatStop::default(); 16];
				let n = rng.below(5) as i32;
				for (i, s) in stops.iter_mut().take(n as usize).enumerate() {
					*s = CompatStop {
						red: rng.next() as u8,
						green: rng.next() as u8,
						blue: rng.next() as u8,
						alpha: rng.next() as u8,
						offset: (i * 60) as f32,
					};
				}
				let mut params = [0f32; 5];
				for p in &mut params {
					*p = rng.below(400) as f32 / 2.0;
				}
				Op::Gradient(CompatGradient {
					kind: rng.below(5) as i32,
					stop_count: n,
					stops,
					params,
				})
			}
			10 => Op::Cap(1, rng.below(1000) as i32, rng.below(100) as u32),
			_ => Op::Int32(rng.next() as i32),
		};
		// keep every call valid: attachments need a started message
		let open = !matches!(
			script.iter().rev().find(|o| matches!(
				o,
				Op::Start { .. } | Op::End { .. } | Op::Flush { .. } | Op::Cancel
			)),
			Some(Op::End { .. } | Op::Flush { .. } | Op::Cancel)
		);
		let attaches = !matches!(
			op,
			Op::Start { .. } | Op::End { .. } | Op::Flush { .. } | Op::Cancel | Op::Cap(..)
		);
		if attaches && !open {
			script.push(Op::Start {
				code: 1,
				min_size: 0,
			});
		}
		script.push(op);
	}
	script.push(Op::Flush {
		reply: rng.below(2) == 0,
	});
	script
}

#[test]
fn random_scripts() {
	let mut rng = Rng(0x5eed_a1b2_c3d4_e5f6);
	let checked = std::sync::atomic::AtomicU32::new(0);
	for round in 0..300 {
		let script = random_script(&mut rng);
		let result = std::panic::catch_unwind(|| {
			let (_, statuses) = same_bytes_and_status(&script);
			// Receivers are checked when every call worked; a message that
			// outgrew kMaxBufferSize fails the same way on both sides
			// (compared above), but expected_messages() does not model it.
			if statuses.iter().all(|&s| s == B_OK) {
				check(&script);
				checked.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
			}
		});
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
	eprintln!(
		"receivers checked on {} of 300 scripts",
		checked.load(std::sync::atomic::Ordering::Relaxed)
	);
	assert!(
		checked.load(std::sync::atomic::Ordering::Relaxed) >= 150,
		"too few scripts reach the receiver checks"
	);
}
