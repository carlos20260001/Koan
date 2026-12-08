# gVisor's runsc for the launch_daemon's [Sandboxed] units
# (docs/koan/LAUNCH-DAEMON-GVISOR.md). VOS_GVISOR picks where it comes from:
#
#   none      no runsc; [Sandboxed] units fail to start
#   prebuilt  gVisor's release tarball for the target arch, checked against
#             the SHA-512 pinned below (at configure time)
#   source    built from the pinned commit with gVisor's own
#             "make release-tarball" (Bazel in a container: needs a docker
#             CLI, builds for the host arch only; meant for CI)
#
# runsc and its gvisor-bin/ directory (runsc looks for its helpers beside
# itself) go to /usr/libexec/launch_daemon/gvisor in the vos-gvisor package,
# with gVisor's licence (Apache-2.0).

set(VOS_GVISOR "none" CACHE STRING
	"Where gVisor's runsc comes from: none, prebuilt or source")
set_property(CACHE VOS_GVISOR PROPERTY STRINGS none prebuilt source)

# Pins: every mode uses the same gVisor release.
set(VOS_GVISOR_RELEASE "20261130.0")
set(VOS_GVISOR_SHA512_AMD64
	"8f8f9763dc3dc7df0962ad1cd694d06542154f9b56bfc5d385d94efb698a55e5bef9835841840f173725c3a8f029c33d786f6902225dbd05edeb5984fa2c2a55")
set(VOS_GVISOR_SHA512_ARM64
	"a4b84d18a5908a9aecf9fc4267d0832d8232a7cb199bd0b29a71c7f08aace9935a2fc98f543b29ac1479524a59a2837ba5e1716d2cf81cf1d0714cb83d07c617")
# The commit of the tag release-20261130.0, its source archive and LICENSE.
set(VOS_GVISOR_COMMIT "9ad4efe6c12ee65ef8a6103dc84beee7ade14cbe")
set(VOS_GVISOR_SOURCE_SHA256
	"0c5ca6777771819d2bc338aac3bd2ccb74a741c7d3cc92aeb4b65a44f95e2104")
set(VOS_GVISOR_LICENSE_SHA256
	"0fbab5c58efbdf6d31e8085214f2dd821659c03d73cff3ed2b08e98826ea1cd9")

set(_gvisor_releases "https://storage.googleapis.com/gvisor/releases/release")
set(_gvisor_github "https://github.com/gvisor/gvisor")
set(_gvisor_destination "/usr/libexec/launch_daemon/gvisor")

set(_gvisor_modes none prebuilt source)
if(NOT VOS_GVISOR IN_LIST _gvisor_modes)
	message(FATAL_ERROR
		"VOS_GVISOR is \"${VOS_GVISOR}\"; use none, prebuilt or source")
endif()

# gVisor builds for x86_64 and aarch64 only.
set(_gvisor_mode "${VOS_GVISOR}")
if(VITRUVIAN_EFFECTIVE_ARCH STREQUAL "amd64")
	set(_gvisor_arch "x86_64")
	set(_gvisor_sha512 "${VOS_GVISOR_SHA512_AMD64}")
elseif(VITRUVIAN_EFFECTIVE_ARCH STREQUAL "arm64")
	set(_gvisor_arch "aarch64")
	set(_gvisor_sha512 "${VOS_GVISOR_SHA512_ARM64}")
elseif(NOT _gvisor_mode STREQUAL "none")
	message(STATUS "gVisor: no runsc for ${VITRUVIAN_EFFECTIVE_ARCH}; "
		"VOS_GVISOR=${VOS_GVISOR} taken as none")
	set(_gvisor_mode "none")
endif()

if(_gvisor_mode STREQUAL "none")
	message(STATUS "gVisor: none")
	return()
endif()

set(_gvisor_work "${CMAKE_BINARY_DIR}/gvisor/${VOS_GVISOR_RELEASE}/${_gvisor_arch}")
set(_gvisor_tree "${_gvisor_work}/tree")
file(MAKE_DIRECTORY "${_gvisor_work}")

# The licence, for every mode (Apache-2.0, section 4).
file(DOWNLOAD
	"https://raw.githubusercontent.com/gvisor/gvisor/${VOS_GVISOR_COMMIT}/LICENSE"
	"${_gvisor_work}/LICENSE"
	EXPECTED_HASH SHA256=${VOS_GVISOR_LICENSE_SHA256}
	TLS_VERIFY ON)

if(_gvisor_mode STREQUAL "prebuilt")
	# Skipped when the tarball is already there with the pinned hash; a
	# file that does not match fails the configure.
	set(_gvisor_tarball "${_gvisor_work}/gvisor.tar.bz2")
	file(DOWNLOAD
		"${_gvisor_releases}/${VOS_GVISOR_RELEASE}/${_gvisor_arch}/gvisor.tar.bz2"
		"${_gvisor_tarball}"
		EXPECTED_HASH SHA512=${_gvisor_sha512}
		TLS_VERIFY ON)

	# Extracted again whenever the pinned tarball changes.
	set(_gvisor_stamp "${_gvisor_work}/tree.stamp")
	set(_gvisor_stamped "")
	if(EXISTS "${_gvisor_stamp}")
		file(READ "${_gvisor_stamp}" _gvisor_stamped)
	endif()
	if(NOT _gvisor_stamped STREQUAL _gvisor_sha512
			OR NOT EXISTS "${_gvisor_tree}/runsc")
		file(REMOVE_RECURSE "${_gvisor_tree}")
		file(ARCHIVE_EXTRACT INPUT "${_gvisor_tarball}"
			DESTINATION "${_gvisor_tree}")
		file(WRITE "${_gvisor_stamp}" "${_gvisor_sha512}")
	endif()
	message(STATUS "gVisor: prebuilt release ${VOS_GVISOR_RELEASE} "
		"(${_gvisor_arch})")

elseif(_gvisor_mode STREQUAL "source")
	# gVisor's build container runs Bazel for the machine it runs on.
	set(_gvisor_host_arch "${CMAKE_HOST_SYSTEM_PROCESSOR}")
	if(_gvisor_host_arch STREQUAL "arm64")
		set(_gvisor_host_arch "aarch64")
	elseif(_gvisor_host_arch STREQUAL "AMD64")
		set(_gvisor_host_arch "x86_64")
	endif()
	if(NOT _gvisor_host_arch STREQUAL _gvisor_arch)
		message(FATAL_ERROR "VOS_GVISOR=source builds for the host "
			"(${_gvisor_host_arch}) only, the target is ${_gvisor_arch}; "
			"use VOS_GVISOR=prebuilt")
	endif()
	find_program(VOS_GVISOR_DOCKER docker)
	if(NOT VOS_GVISOR_DOCKER)
		message(FATAL_ERROR "VOS_GVISOR=source needs a docker CLI "
			"(podman's docker shim works); none found")
	endif()

	include(ExternalProject)
	ExternalProject_Add(gvisor_source
		URL "${_gvisor_github}/archive/${VOS_GVISOR_COMMIT}.tar.gz"
		URL_HASH SHA256=${VOS_GVISOR_SOURCE_SHA256}
		DOWNLOAD_NAME "gvisor-${VOS_GVISOR_COMMIT}.tar.gz"
		PREFIX "${_gvisor_work}/source"
		BUILD_IN_SOURCE TRUE
		CONFIGURE_COMMAND ""
		BUILD_COMMAND make release-tarball
			"DESTINATION=${_gvisor_work}/source/out"
		INSTALL_COMMAND ${CMAKE_COMMAND} -E rm -rf "${_gvisor_tree}"
		COMMAND ${CMAKE_COMMAND} -E make_directory "${_gvisor_tree}"
		COMMAND ${CMAKE_COMMAND} -E chdir "${_gvisor_tree}"
			${CMAKE_COMMAND} -E tar xjf
			"${_gvisor_work}/source/out/gvisor.tar.bz2"
		LOG_BUILD TRUE
		USES_TERMINAL_BUILD TRUE)
	message(STATUS "gVisor: built from ${VOS_GVISOR_COMMIT} (${_gvisor_arch})")
endif()

install(PROGRAMS "${_gvisor_tree}/runsc"
	DESTINATION "${_gvisor_destination}"
	COMPONENT gvisor)
install(DIRECTORY "${_gvisor_tree}/gvisor-bin"
	DESTINATION "${_gvisor_destination}"
	USE_SOURCE_PERMISSIONS
	COMPONENT gvisor)
install(FILES "${_gvisor_work}/LICENSE"
	DESTINATION /usr/share/doc/vos-gvisor
	RENAME copyright
	COMPONENT gvisor)

set(CPACK_DEBIAN_GVISOR_PACKAGE_NAME "vos-gvisor")
# Every gVisor binary is statically linked: no dependencies.
set(CPACK_DEBIAN_GVISOR_DESCRIPTION
	"gVisor's runsc ${VOS_GVISOR_RELEASE} for the launch_daemon's sandboxed units (Apache-2.0)")
