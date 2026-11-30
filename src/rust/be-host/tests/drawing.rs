//! as-bitmap-drawing-engine, as-drawing-engine, as-server-font and
//! as-app-font-manager: app_server's own drawing and font code through the
//! bindings, drawing into a bitmap.
//!
//! Ignored on the build host: a DrawingEngine's Painter starts with the
//! default font of gFontManager, the GlobalFontManager app_server creates
//! at startup, which is a BLooper scanning the system font directories
//! (threads, the storage kit, node monitoring) that be-host does not
//! provide. They link here, so the bindings and app_server's code are
//! known to fit together; run them where libbe and the font manager are
//! real (`cargo test -- --ignored`).

use as_app_font_manager::AppFontManager;
use as_bitmap_drawing_engine::{BitmapDrawingEngine, B_RGBA32};
use as_server_font::ServerFont;
use be_host as _;
use be_region::Region;
use be_wire::{clipping_rect, rgb_color, BPoint, BRect, Gradient, GradientKind};
use std::sync::Arc;

fn rect(l: f32, t: f32, r: f32, b: f32) -> BRect {
	BRect {
		left: l,
		top: t,
		right: r,
		bottom: b,
	}
}

fn color(r: u8, g: u8, b: u8) -> rgb_color {
	rgb_color {
		red: r,
		green: g,
		blue: b,
		alpha: 255,
	}
}

/// B, G, R, A as the bitmap holds them.
fn bgra(c: rgb_color) -> [u8; 4] {
	[c.blue, c.green, c.red, c.alpha]
}

#[test]
#[ignore = "needs gFontManager (GlobalFontManager), not on the build host"]
fn shapes_land_on_the_pixels() {
	let mut bitmap = BitmapDrawingEngine::new(B_RGBA32).unwrap();
	bitmap.set_size(64, 48).unwrap();
	{
		let mut engine = bitmap.engine();
		assert!(engine.lock_parallel());
		engine.fill_rect_color(rect(0.0, 0.0, 63.0, 47.0), color(255, 255, 255));
		engine.fill_rect_color(rect(10.0, 10.0, 19.0, 19.0), color(255, 0, 0));
		engine.stroke_line_color(
			BPoint { x: 0.0, y: 40.0 },
			BPoint { x: 63.0, y: 40.0 },
			color(0, 0, 255),
		);
		engine.set_high_color(color(0, 128, 0));
		engine.draw_ellipse(rect(30.0, 5.0, 59.0, 34.0), true);
		engine.unlock_parallel();
	}
	let pixels = bitmap.export(64, 48, B_RGBA32).unwrap();
	assert_eq!(pixels.at(0, 0), bgra(color(255, 255, 255)));
	assert_eq!(pixels.at(10, 10), bgra(color(255, 0, 0)));
	assert_eq!(pixels.at(19, 19), bgra(color(255, 0, 0)));
	assert_eq!(
		pixels.at(20, 20),
		bgra(color(255, 255, 255)),
		"FillRect's right/bottom are inclusive"
	);
	assert_eq!(pixels.at(5, 40), bgra(color(0, 0, 255)));
	assert_eq!(
		pixels.at(44, 20),
		bgra(color(0, 128, 0)),
		"inside the ellipse"
	);
	assert_eq!(
		pixels.at(31, 6),
		bgra(color(255, 255, 255)),
		"outside it, in its bounds' corner"
	);
}

#[test]
#[ignore = "needs gFontManager (GlobalFontManager), not on the build host"]
fn clipping_and_gradients() {
	let mut bitmap = BitmapDrawingEngine::new(B_RGBA32).unwrap();
	bitmap.set_size(40, 40).unwrap();
	{
		let mut engine = bitmap.engine();
		assert!(engine.lock_parallel());
		engine.fill_rect_color(rect(0.0, 0.0, 39.0, 39.0), color(0, 0, 0));
		let mut clip = Region::from_rect(clipping_rect {
			left: 0,
			top: 0,
			right: 39,
			bottom: 39,
		});
		clip.exclude_rect(clipping_rect {
			left: 10,
			top: 10,
			right: 29,
			bottom: 29,
		});
		engine.constrain_clipping(&clip);
		let gradient = Gradient {
			stops: vec![(color(255, 0, 0), 0.0), (color(0, 0, 255), 255.0)],
			kind: GradientKind::Linear {
				start: BPoint { x: 0.0, y: 0.0 },
				end: BPoint { x: 39.0, y: 0.0 },
			},
		};
		engine.fill_rect_gradient(rect(0.0, 0.0, 39.0, 39.0), &gradient);
		engine.unlock_parallel();
	}
	let pixels = bitmap.export(40, 40, B_RGBA32).unwrap();
	assert_eq!(
		pixels.at(20, 20),
		bgra(color(0, 0, 0)),
		"the hole in the clipping is left alone"
	);
	let left = pixels.at(0, 5);
	let right = pixels.at(39, 5);
	assert!(left[2] > 240 && left[0] < 15, "red at the start: {left:?}");
	assert!(
		right[0] > 240 && right[2] < 15,
		"blue at the end: {right:?}"
	);
}

fn test_font() -> Option<String> {
	let path = std::env::var("VOS_TEST_FONT")
		.unwrap_or_else(|_| "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf".into());
	std::path::Path::new(&path).exists().then_some(path)
}

#[test]
#[ignore = "needs gFontManager and the storage kit, not on the build host"]
fn text_is_measured_and_drawn() {
	let Some(path) = test_font() else {
		eprintln!("no test font; set VOS_TEST_FONT");
		return;
	};
	let manager = Arc::new(AppFontManager::new().unwrap());
	// From memory: loading from a file needs the storage kit, which
	// be-host does not provide.
	let id = manager
		.add_memory(std::fs::read(&path).unwrap(), 0, 0)
		.unwrap();
	let mut font = ServerFont::new(&manager, id, 20.0).unwrap();
	assert_eq!(font.family(), "DejaVu Sans");
	assert_eq!(font.style(), "Book");
	assert_eq!(font.size(), 20.0);

	let height = font.height();
	assert!(height.ascent > 10.0 && height.ascent < 25.0, "{height:?}");
	assert!(height.descent > 2.0 && height.descent < 10.0, "{height:?}");
	let width = font.string_width("Hello");
	assert!(width > 40.0 && width < 80.0, "{width}");
	let advances = font.escapements("Hi").unwrap();
	assert_eq!(advances.len(), 2);
	assert!(
		advances[0].x > 0.5 && advances[0].x < 1.0,
		"em units: {advances:?}"
	);
	font.set_size(40.0);
	assert!((font.string_width("Hello") - 2.0 * width).abs() < 2.0);
	font.set_size(20.0);

	let mut bitmap = BitmapDrawingEngine::new(B_RGBA32).unwrap();
	bitmap.set_size(120, 40).unwrap();
	let end;
	{
		let mut engine = bitmap.engine();
		assert!(engine.lock_parallel());
		engine.fill_rect_color(rect(0.0, 0.0, 119.0, 39.0), color(255, 255, 255));
		engine.set_font(&font);
		engine.set_high_color(color(0, 0, 0));
		engine.set_low_color(color(255, 255, 255));
		assert_eq!(engine.string_width("Hello"), width);
		end = engine.draw_string("Hello", BPoint { x: 5.0, y: 28.0 });
		engine.unlock_parallel();
	}
	assert!(
		(end.x - (5.0 + width)).abs() < 0.5,
		"pen ends after the string: {end:?}"
	);
	let pixels = bitmap.export(120, 40, B_RGBA32).unwrap();
	let inked = (0..40)
		.flat_map(|y| (0..120).map(move |x| (x, y)))
		.filter(|&(x, y)| pixels.at(x, y)[0] < 128)
		.collect::<Vec<_>>();
	assert!(
		inked.len() > 50,
		"glyphs drawn: {} dark pixels",
		inked.len()
	);
	assert!(inked
		.iter()
		.all(|&(x, y)| x >= 5 && (x as f32) <= end.x + 1.0 && y <= 33));
}
