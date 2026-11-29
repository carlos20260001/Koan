# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# VkTeapot draws GLTeapot's teapot with Vulkan in a BView, through
# VK_RENKU_surface (headers/os/vulkan/vulkan_renku.h) and the view surface
# layer (src/add-ons/vulkan/view_surface). Its model
# is GLTeapot's (../glteapot/teapot_data.rdef). The shaders are compiled
# to SPIR-V at build time with glslc, a build-host tool.

if(NOT TARGET VkLayer_vos_view_surface)
	message(STATUS "VkTeapot: skipped, needs the Vulkan view surface layer")
	return()
endif()
find_program(VOS_GLSLC glslc NO_CMAKE_FIND_ROOT_PATH)
find_library(VOS_VULKAN_LIBRARY vulkan)
if(NOT VOS_GLSLC OR NOT VOS_VULKAN_LIBRARY)
	message(STATUS "VkTeapot: skipped, needs glslc and libvulkan")
	return()
endif()

set(_shader_includes "")
foreach(_stage vert frag)
	set(_source "${CMAKE_CURRENT_SOURCE_DIR}/teapot.${_stage}")
	set(_output "${CMAKE_CURRENT_BINARY_DIR}/teapot.${_stage}.inc")
	add_custom_command(
		OUTPUT "${_output}"
		COMMAND "${VOS_GLSLC}" -O -mfmt=c -o "${_output}" "${_source}"
		DEPENDS "${_source}"
		COMMENT "Compiling teapot.${_stage} to SPIR-V"
		VERBATIM)
	list(APPEND _shader_includes "${_output}")
endforeach()

Application(
	VkTeapot

	SOURCES
		VkTeapot.cpp
		${_shader_includes}

	INCLUDES
		"${CMAKE_CURRENT_BINARY_DIR}"
		"${PROJECT_SOURCE_DIR}/headers/os"

	LIBS ${VOS_VULKAN_LIBRARY}
	RDEF VkTeapot.rdef
)
