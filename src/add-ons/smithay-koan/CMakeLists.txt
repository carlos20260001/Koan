# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.
#
# smithay-koan, the Wayland server inside app_server (ARCHITECTURE.md,
# PORTING.md M14). Cargo builds the static library; this file only drives
# it and gives app_server an imported target, smithay_koan, with the C
# headers in include/. Added by src/servers/app when VOS_WITH_SMITHAY_KOAN
# is ON.

find_package(PkgConfig REQUIRED)
pkg_check_modules(KOAN_PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
pkg_check_modules(KOAN_XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)

# Build-host tool: never look for it in the target chroot.
find_program(VOS_CARGO cargo NO_CMAKE_FIND_ROOT_PATH)
if(NOT VOS_CARGO)
	message(FATAL_ERROR "VOS_WITH_SMITHAY_KOAN is ON but cargo is missing "
		"(the build image installs it)")
endif()

# Rust builds for the machine it runs on.
if(NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL CMAKE_SYSTEM_PROCESSOR)
	message(FATAL_ERROR "VOS_WITH_SMITHAY_KOAN: cross builds are not "
		"supported yet (host ${CMAKE_HOST_SYSTEM_PROCESSOR}, target "
		"${CMAKE_SYSTEM_PROCESSOR})")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set(_sk_profile dev)
	set(_sk_profile_dir debug)
else()
	set(_sk_profile release)
	set(_sk_profile_dir release)
endif()

set(_sk_target "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(_sk_lib "${_sk_target}/${_sk_profile_dir}/libsmithay_koan.a")

# Cargo decides what to rebuild. Locked to Cargo.lock; the crates come
# from crates.io (not vendored yet, ARCHITECTURE.md open decision 1), into
# a CARGO_HOME of the build tree so the toolchain's stays read-only.
add_custom_target(smithay_koan_cargo ALL
	COMMAND ${CMAKE_COMMAND} -E env
		"CARGO_HOME=${CMAKE_CURRENT_BINARY_DIR}/cargo-home"
		"CARGO_TARGET_DIR=${_sk_target}"
		"${VOS_CARGO}" build --locked --profile ${_sk_profile}
			-p smithay-koan --lib
	WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
	BYPRODUCTS "${_sk_lib}"
	COMMENT "Building smithay-koan"
	USES_TERMINAL
	VERBATIM
)

add_library(smithay_koan STATIC IMPORTED GLOBAL)
set_target_properties(smithay_koan PROPERTIES
	IMPORTED_LOCATION "${_sk_lib}"
	INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/include"
	INTERFACE_LINK_LIBRARIES
		"PkgConfig::KOAN_PIXMAN;PkgConfig::KOAN_XKBCOMMON;pthread;dl;m;rt;util")
add_dependencies(smithay_koan smithay_koan_cargo)
