//! Rust sender to Rust receiver over MemKernel. The byte-for-byte checks
//! against the C++ classes are in be-link-compat.

use be_kernel::*;
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_wire::*;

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

#[test]
fn messages_batch_into_one_port_write() {
	let kernel = MemKernel::new();
	let port = kernel.create_port(7);
	let mut sender = LinkSender::new(&kernel, port);

	sender.start_message(10, 0).unwrap();
	sender.attach(&42i32).unwrap();
	sender.start_message(11, 0).unwrap();
	sender.attach_string(b"hello", None).unwrap();
	sender.flush(None, true).unwrap();

	let (code, bytes, caps) = kernel.take(port).unwrap();
	assert_eq!(code, i32::from_be_bytes(*b"_PTL"));
	assert!(caps.is_empty());
	// two headers, an int32, a length and five bytes
	assert_eq!(bytes.len(), 12 + 4 + 12 + 4 + 5);
	assert!(kernel.take(port).is_none());

	kernel.put(port, code, &bytes);
	let mut receiver = LinkReceiver::new(&kernel, port);
	assert_eq!(receiver.get_next_message(None).unwrap(), 10);
	assert!(!receiver.needs_reply());
	assert_eq!(receiver.read::<i32>().unwrap(), 42);
	assert_eq!(receiver.get_next_message(None).unwrap(), 11);
	assert!(receiver.needs_reply());
	assert_eq!(receiver.read_string().unwrap(), b"hello");
	assert_eq!(receiver.get_next_message(None), Err(Error::WOULD_BLOCK));
}

#[test]
fn reading_past_the_message_fails_until_the_next_one() {
	let kernel = MemKernel::new();
	let port = kernel.create_port(1);
	let mut sender = LinkSender::new(&kernel, port);
	sender.start_message(1, 0).unwrap();
	sender.attach(&1u8).unwrap();
	sender.start_message(2, 0).unwrap();
	sender.attach(&2u32).unwrap();
	sender.flush(None, false).unwrap();

	let mut receiver = LinkReceiver::new(&kernel, port);
	assert_eq!(receiver.get_next_message(None).unwrap(), 1);
	assert_eq!(receiver.read::<u32>(), Err(Error::BAD_VALUE));
	assert_eq!(receiver.read::<u8>(), Err(Error::BAD_VALUE));
	assert_eq!(receiver.get_next_message(None).unwrap(), 2);
	assert_eq!(receiver.read::<u32>().unwrap(), 2);
}

#[test]
fn composite_values_round_trip() {
	let kernel = MemKernel::new();
	let port = kernel.create_port(1);
	let region = Region {
		bounds: rect(0, 0, 20, 10),
		rects: vec![rect(0, 0, 20, 4), rect(5, 5, 9, 10)],
	};
	let shape = Shape {
		ops: vec![0x1000_0002, 0x8000_0000],
		points: vec![pt(1.0, 2.0), pt(3.5, -4.0)],
	};
	let color = rgb_color {
		red: 1,
		green: 2,
		blue: 3,
		alpha: 4,
	};
	let gradients = [
		Gradient {
			stops: vec![(color, 0.0), (color, 255.0)],
			kind: GradientKind::Linear {
				start: pt(0.0, 0.0),
				end: pt(9.0, 9.0),
			},
		},
		Gradient {
			stops: vec![],
			kind: GradientKind::Radial {
				center: pt(1.0, 1.0),
				radius: 3.0,
			},
		},
		Gradient {
			stops: vec![(color, 7.0)],
			kind: GradientKind::RadialFocus {
				center: pt(1.0, 1.0),
				focal: pt(2.0, 2.0),
				radius: 3.0,
			},
		},
		Gradient {
			stops: vec![],
			kind: GradientKind::Diamond {
				center: pt(5.0, 6.0),
			},
		},
		Gradient {
			stops: vec![],
			kind: GradientKind::Conic {
				center: pt(5.0, 6.0),
				angle: 45.0,
			},
		},
	];
	let transform = [1.0, 0.5, -0.5, 1.0, 10.0, 20.0];

	let mut sender = LinkSender::new(&kernel, port);
	sender.start_message(5, 0).unwrap();
	sender.attach_region(&region).unwrap();
	sender.attach_region(&Region::empty()).unwrap();
	sender.attach_shape(&shape).unwrap();
	for g in &gradients {
		sender.attach_gradient(g).unwrap();
	}
	sender.attach_affine_transform(&transform).unwrap();
	sender.flush(None, false).unwrap();

	let mut receiver = LinkReceiver::new(&kernel, port);
	assert_eq!(receiver.get_next_message(None).unwrap(), 5);
	assert_eq!(receiver.read_region().unwrap(), region);
	assert_eq!(receiver.read_region().unwrap(), Region::empty());
	assert_eq!(receiver.read_shape().unwrap(), shape);
	for g in &gradients {
		assert_eq!(&receiver.read_gradient().unwrap(), g);
	}
	assert_eq!(receiver.read_affine_transform().unwrap(), transform);
}

#[test]
fn large_attachments_go_through_an_area() {
	let kernel = MemKernel::new();
	let port = kernel.create_port(3);
	let big: Vec<u8> = (0..100_000u32).map(|i| (i * 7) as u8).collect();

	let mut sender = LinkSender::new(&kernel, port);
	sender.start_message(9, big.len()).unwrap();
	sender.attach_bytes(&big).unwrap();
	sender.flush(None, false).unwrap();
	assert_eq!(kernel.area_count(), 1);

	let mut receiver = LinkReceiver::new(&kernel, port);
	receiver.get_next_message(None).unwrap();
	let mut out = vec![0u8; big.len()];
	receiver.read_bytes(&mut out).unwrap();
	assert_eq!(out, big);
	assert_eq!(kernel.area_count(), 0);
}

#[test]
fn caps_travel_with_the_flush() {
	let kernel = MemKernel::new();
	let port = kernel.create_port(3);
	let mut sender = LinkSender::new(&kernel, port);
	sender.start_message(1, 0).unwrap();
	sender.attach(&5i32).unwrap();
	sender.attach_vref_cap(port_cap_in {
		kind: 1,
		vref_id_: 77,
		buffer_offset: 12,
		_pad: 0,
	});
	sender.flush(None, false).unwrap();

	let mut receiver = LinkReceiver::new(&kernel, port);
	receiver.set_want_sender(true);
	receiver.get_next_message(None).unwrap();
	assert_eq!(receiver.sender().unwrap().sender_team, 3);
	let caps = receiver.take_vref_caps();
	assert_eq!(caps.len(), 1);
	assert_eq!(
		(caps[0].kind, caps[0].vref_id_, caps[0].buffer_offset),
		(1, 77, 12)
	);
}
