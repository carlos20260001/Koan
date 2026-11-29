# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# Vulkan in a BView (headers/os/vulkan/vulkan_renku.h: RenkuOS's
# VK_RENKU_surface interface over VK_EXT_headless_surface): an implicit
# Vulkan layer that shows the driver's own headless swapchains in the view,
# over the system's unmodified loader and drivers (PORTING.md M11 P6).
#
# Two libraries: the layer, which every Vulkan program loads and which
# therefore links no BeAPI library, and the view presenter, which the layer
# opens only when a program makes a surface on a view.

find_path(VOS_VULKAN_LAYER_INCLUDE vulkan/vk_layer.h)
if(NOT VOS_VULKAN_LAYER_INCLUDE)
	message(STATUS "Vulkan view surface: skipped, needs the Vulkan headers "
		"(libvulkan-dev)")
	return()
endif()

add_library(VkLayer_vos_view_surface SHARED Layer.cpp)
target_include_directories(VkLayer_vos_view_surface PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${PROJECT_SOURCE_DIR}/headers/os"
	"${VOS_VULKAN_LAYER_INCLUDE}")
set_target_properties(VkLayer_vos_view_surface PROPERTIES
	CXX_VISIBILITY_PRESET hidden
	VISIBILITY_INLINES_HIDDEN ON)
target_link_libraries(VkLayer_vos_view_surface PRIVATE ${CMAKE_DL_LIBS})
target_link_options(VkLayer_vos_view_surface PRIVATE -Wl,--no-undefined)

AddOn(
	vos_view_present
	SHARED

	SOURCES
		ViewPresenter.cpp

	LIBS
		be
		root
)
target_link_options(vos_view_present PRIVATE -Wl,--no-undefined)

message(STATUS "Vulkan view surface: ON")
