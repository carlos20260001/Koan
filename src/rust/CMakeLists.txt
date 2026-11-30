# The Rust bindings to libroot and libbe for an app_server in Rust (see
# Cargo.toml and README.md in this directory).
#
# Cargo builds them; CMake only drives it: the `rust_crates` target builds
# the workspace and the `rust_link` test runs its tests, which call libbe's
# own messaging code through the bindings on the build host. The build
# needs cargo, a C++ compiler and libclang (bindgen reads the tree's
# headers).
#
# Also works on its own: cmake -S src/rust -B <dir> && ctest --test-dir <dir>

cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
	project(vos_rust NONE)
	enable_testing()
endif()

find_program(CARGO_EXECUTABLE cargo HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)

set(RUST_TARGET_DIR "${CMAKE_CURRENT_BINARY_DIR}/target")
set(RUST_CARGO_ARGS
	--manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
	--target-dir "${RUST_TARGET_DIR}"
	--locked
)

add_custom_target(rust_crates ALL
	COMMAND "${CARGO_EXECUTABLE}" build --release --workspace ${RUST_CARGO_ARGS}
	WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
	COMMENT "Building the Rust crates (src/rust)"
	USES_TERMINAL
	VERBATIM
)

add_test(NAME rust_link
	COMMAND "${CARGO_EXECUTABLE}" test --workspace ${RUST_CARGO_ARGS}
	WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
