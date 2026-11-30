//! be-region: BRegion through the bindings.

use be_host as _;
use be_region::Region;
use be_wire::clipping_rect;

fn rect(l: i32, t: i32, r: i32, b: i32) -> clipping_rect {
	clipping_rect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

#[test]
fn arithmetic() {
	let mut a = Region::from_rect(rect(0, 0, 99, 99));
	assert_eq!(a.count_rects(), 1);
	assert_eq!(a.frame(), rect(0, 0, 99, 99));

	// a hole in the middle: four bands' worth of rects
	a.exclude_rect(rect(40, 40, 59, 59));
	assert!(!a.contains(50, 50));
	assert!(a.contains(10, 50));
	assert_eq!(a.frame(), rect(0, 0, 99, 99));
	assert_eq!(
		a.rects(),
		vec![
			rect(0, 0, 99, 39),
			rect(0, 40, 39, 59),
			rect(60, 40, 99, 59),
			rect(0, 60, 99, 99)
		]
	);

	let b = Region::from_rect(rect(50, 0, 149, 49));
	let mut both = a.clone();
	both.intersect_with(&b);
	assert_eq!(
		both.rects(),
		vec![rect(50, 0, 99, 39), rect(60, 40, 99, 49)]
	);

	let mut union = a.clone();
	union.include(&b);
	assert_eq!(union.frame(), rect(0, 0, 149, 99));
	assert!(union.contains(120, 10));
	assert!(!union.contains(45, 55));

	let mut moved = b.clone();
	moved.offset_by(-50, 10);
	assert_eq!(moved.frame(), rect(0, 10, 99, 59));

	assert_ne!(a, b);
	let mut copy = Region::new();
	copy.clone_from(&a);
	assert_eq!(copy, a);
	copy.make_empty();
	assert!(copy.is_empty());
	assert!(!copy.intersects(rect(0, 0, 10, 10)));
}
