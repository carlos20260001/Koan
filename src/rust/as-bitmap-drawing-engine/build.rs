fn main() {
	be_build::app_server_shim(
		"as_bitmap_drawing_engine_shim",
		&["shim/bitmap_drawing_engine_shim.cpp"],
	);
}
