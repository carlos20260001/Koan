fn main() {
	be_build::app_server_shim(
		"as_global_font_manager_shim",
		&["shim/global_font_manager_shim.cpp"],
	);
}
