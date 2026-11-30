//! be-link-sender and be-link-receiver: libbe's link classes through the
//! bindings, over the fake kernel's ports.

use be_host::{create_port, take};
use be_link_receiver::LinkReceiver;
use be_link_sender::LinkSender;
use be_region::Region;
use be_status::Error;
use be_wire::{clipping_rect, rgb_color, BPoint, Gradient, GradientKind, Shape};
use libroot_sys::port_cap_in;

fn pt(x: f32, y: f32) -> BPoint {
	BPoint { x, y }
}

fn rect(l: i32, t: i32, r: i32, b: i32) -> clipping_rect {
	clipping_rect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

#[test]
fn messages_batch_and_come_back() {
	let port = create_port(7);
	let mut s = LinkSender::new(port);
	s.start_message(be_proto::AS_CREATE_APP, 0).unwrap();
	s.attach(&41i32).unwrap();
	s.attach_string(b"application/x-vnd.test", None).unwrap();
	s.start_message(be_proto::AS_GET_DESKTOP, 0).unwrap();
	s.attach(&1.5f32).unwrap();
	s.flush(None, true).unwrap();

	// both messages in one port message with code '_PTL'
	let raw = take(port).unwrap();
	assert_eq!(raw.code, be_proto::wire::kLinkCode);
	assert!(take(port).is_none());
	let again = create_port(7);
	unsafe { libroot_sys::write_port(again, raw.code, raw.data.as_ptr().cast(), raw.data.len()) };

	let mut r = LinkReceiver::new(again);
	assert_eq!(r.get_next_message(None).unwrap(), be_proto::AS_CREATE_APP);
	assert!(!r.needs_reply());
	assert_eq!(r.read::<i32>().unwrap(), 41);
	assert_eq!(r.read_string().unwrap(), b"application/x-vnd.test");
	assert_eq!(r.get_next_message(None).unwrap(), be_proto::AS_GET_DESKTOP);
	assert!(r.needs_reply());
	assert_eq!(r.read::<f32>().unwrap(), 1.5);
	assert_eq!(
		r.read::<i32>(),
		Err(Error::BAD_VALUE),
		"past the end of the message"
	);
	assert_eq!(r.get_next_message(Some(0)), Err(Error::WOULD_BLOCK));
}

#[test]
fn composite_values() {
	let port = create_port(7);
	let mut region = Region::from_rect(rect(0, 0, 99, 99));
	region.exclude_rect(rect(10, 10, 20, 20));
	let shape = Shape {
		ops: vec![0x1000_0001, 0x2000_0002],
		points: vec![pt(0.0, 0.0), pt(1.0, 2.0), pt(3.0, 4.0)],
	};
	let color = rgb_color {
		red: 10,
		green: 20,
		blue: 30,
		alpha: 255,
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
			stops: vec![(color, 7.0)],
			kind: GradientKind::Radial {
				center: pt(1.0, 1.0),
				radius: 3.0,
			},
		},
		Gradient {
			stops: vec![],
			kind: GradientKind::RadialFocus {
				center: pt(1.0, 1.0),
				focal: pt(2.0, 2.0),
				radius: 3.0,
			},
		},
		Gradient {
			stops: vec![(color, 1.0)],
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

	let mut s = LinkSender::new(port);
	s.start_message(be_proto::AS_VIEW_SET_CLIP_REGION, 0)
		.unwrap();
	s.attach_region(&region).unwrap();
	s.attach_region(&Region::new()).unwrap();
	s.attach_shape(&shape).unwrap();
	for g in &gradients {
		s.attach_gradient(g).unwrap();
	}
	s.attach_affine_transform(&transform).unwrap();
	s.flush(None, false).unwrap();

	let mut r = LinkReceiver::new(port);
	assert_eq!(
		r.get_next_message(None).unwrap(),
		be_proto::AS_VIEW_SET_CLIP_REGION
	);
	assert_eq!(r.read_region().unwrap(), region);
	assert!(r.read_region().unwrap().is_empty());
	assert_eq!(r.read_shape().unwrap(), shape);
	for g in &gradients {
		assert_eq!(&r.read_gradient().unwrap(), g);
	}
	assert_eq!(r.read_affine_transform().unwrap(), transform);
}

#[test]
fn watermark_splits_port_messages() {
	let port = create_port(7);
	let mut s = LinkSender::new(port);
	for i in 0..300 {
		s.start_message(i, 0).unwrap();
		s.attach(&i).unwrap();
	}
	s.flush(None, false).unwrap();

	let mut r = LinkReceiver::new(port);
	for i in 0..300 {
		assert_eq!(r.get_next_message(Some(0)).unwrap(), i);
		assert_eq!(r.read::<i32>().unwrap(), i);
	}
	assert!(!r.has_messages());
}

#[test]
fn large_attachments_and_caps() {
	let port = create_port(be_host::OWN_TEAM);
	let big: Vec<u8> = (0..100_000u32).map(|i| (i % 251) as u8).collect();
	let areas = be_host::area_count();

	let mut s = LinkSender::new(port);
	s.start_message(1, big.len()).unwrap();
	s.attach_bytes(&big).unwrap();
	s.attach_vref_caps(&[port_cap_in {
		kind: 1,
		vref_id_: 77,
		buffer_offset: 12,
		_pad: 0,
	}])
	.unwrap();
	assert!(s.has_vref_caps());
	s.flush(None, false).unwrap();
	assert!(!s.has_vref_caps());

	let mut r = LinkReceiver::new(port);
	r.get_next_message(None).unwrap();
	let mut out = vec![0u8; big.len()];
	r.read_bytes(&mut out).unwrap();
	assert_eq!(out, big);
	let caps = r.take_vref_caps();
	assert_eq!(caps.len(), 1);
	assert_eq!((caps[0].vref_id_, caps[0].buffer_offset), (77, 12));
	assert_eq!(be_host::area_count(), areas);
}

#[test]
fn errors() {
	let port = create_port(7);
	let mut s = LinkSender::new(port);
	assert_eq!(s.attach(&1i32), Err(Error::NO_INIT));
	s.start_message(1, 0).unwrap();
	assert_eq!(s.attach_bytes(&[]), Err(Error::BAD_VALUE));
	assert_eq!(
		s.attach(&1i32),
		Err(Error::BAD_VALUE),
		"the sender stays failed"
	);
	s.cancel_message();
	s.start_message(2, 0).unwrap();
	s.attach(&3i32).unwrap();
	s.flush(None, false).unwrap();

	let mut r = LinkReceiver::new(port);
	assert_eq!(r.get_next_message(None).unwrap(), 2);
	assert_eq!(r.read::<i32>().unwrap(), 3);
}
