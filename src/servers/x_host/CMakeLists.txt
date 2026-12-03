# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# X11 programs on the desktop (PORTING.md M12): yserver (3rdparty/yserver,
# Rust) runs rootless, and x_host shows every X top-level as a native
# window. Off by default: it needs a Rust toolchain and glslc, which the
# build image has but a plain host build may not.

option(VOS_WITH_YSERVER
	"Build the X server (3rdparty/yserver) and its native window host" OFF)
if(NOT VOS_WITH_YSERVER)
	message(STATUS "X server (yserver): OFF")
	return()
endif()

set(_ys_src "${PROJECT_SOURCE_DIR}/3rdparty/yserver")
if(NOT EXISTS "${_ys_src}/Cargo.toml")
	message(FATAL_ERROR "VOS_WITH_YSERVER is ON but 3rdparty/yserver is not "
		"checked out (git submodule update --init 3rdparty/yserver)")
endif()
if(NOT EXISTS "${_ys_src}/vendor")
	message(FATAL_ERROR "VOS_WITH_YSERVER is ON but 3rdparty/yserver has no "
		"vendored crates (its koan branch carries them)")
endif()

# Build-host tools: never look for them in the target chroot.
find_program(VOS_CARGO cargo NO_CMAKE_FIND_ROOT_PATH)
find_program(VOS_GLSLC glslc NO_CMAKE_FIND_ROOT_PATH)
if(NOT VOS_CARGO OR NOT VOS_GLSLC)
	message(FATAL_ERROR "VOS_WITH_YSERVER is ON but cargo or glslc is "
		"missing (the build image installs both)")
endif()

# Rust builds for the machine it runs on; a cross build would need the
# target's Rust standard library and a linker for it.
if(NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL CMAKE_SYSTEM_PROCESSOR)
	message(FATAL_ERROR "VOS_WITH_YSERVER: cross builds are not supported "
		"yet (host ${CMAKE_HOST_SYSTEM_PROCESSOR}, target "
		"${CMAKE_SYSTEM_PROCESSOR})")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set(_ys_profile dev)
	set(_ys_profile_dir debug)
else()
	set(_ys_profile release)
	set(_ys_profile_dir release)
endif()

set(_ys_target "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(_ys_bin "${_ys_target}/${_ys_profile_dir}/yserver")

# Cargo decides what to rebuild; this runs whenever the build does, and
# does nothing when the sources are unchanged. Offline and locked: every
# crate comes from the fork's vendor/ directory. CARGO_HOME is the build
# tree's, so the toolchain's own stays read-only.
add_custom_target(yserver ALL
	COMMAND ${CMAKE_COMMAND} -E env
		"CARGO_HOME=${CMAKE_CURRENT_BINARY_DIR}/cargo-home"
		"CARGO_TARGET_DIR=${_ys_target}"
		"GLSLC=${VOS_GLSLC}"
		"${VOS_CARGO}" build --offline --locked
			--profile ${_ys_profile} -p yserver --bin yserver
	WORKING_DIRECTORY "${_ys_src}"
	BYPRODUCTS "${_ys_bin}"
	COMMENT "Building yserver"
	USES_TERMINAL
	VERBATIM
)

install(PROGRAMS "${_ys_bin}"
	DESTINATION /system/servers
	COMPONENT runtime)

# The native window host: one window per X top-level.
Server(
	x_host
	SOURCES
		XClients.cpp
		XHost.cpp
		XWindow.cpp

	LIBS shared

	INCLUDES
		"${PROJECT_SOURCE_DIR}/src/add-ons/input_server/devices/keyboard"
	RDEF x_host.rdef
)
# build/profiles/base.cmake lists it in SYSTEM_SERVERS.
add_dependencies(x_host yserver)

message(STATUS "X server (yserver): ON (${_ys_profile})")
UsePrivateHeaders(x_host app interface shared)
