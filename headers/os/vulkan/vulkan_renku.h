/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VULKAN_RENKU_H_
#define VULKAN_RENKU_H_ 1

/*
 * VK_RENKU_surface: a VkSurfaceKHR on a BView, with RenkuOS's interface
 * (vkCreateSurfaceRENKU, VkSurfaceCreateInfoRENKU; tag and extension
 * number registered with Khronos), so programs written for it build here
 * unchanged.
 *
 * Here it is built on standard Vulkan, which the system's unmodified loader
 * and Mesa drivers already have: the extension name is the one of
 * VK_EXT_headless_surface, and vkCreateSurfaceRENKU() makes a headless
 * surface with the view's create info chained to it. The implicit layer
 * VK_LAYER_VOS_view_surface recognises that chain and shows every frame
 * presented to the surface's swapchains in the view; the swapchain itself
 * is the driver's own. Without the layer the program still runs, and its
 * frames go nowhere.
 *
 * Enable VK_KHR_surface and VK_RENKU_SURFACE_EXTENSION_NAME on the instance
 * and VK_KHR_swapchain on the device. The view must outlive the surface.
 * Its bounds are the surface's current extent (UINT32_MAX while its window
 * is too busy to say); a present after the view changed size returns
 * VK_SUBOPTIMAL_KHR. Formats: B8G8R8A8 UNORM and SRGB, opaque.
 *
 * Programs that look for the literal string "VK_RENKU_surface" instead of
 * the macro do not find it: compare with VK_RENKU_SURFACE_EXTENSION_NAME.
 */

#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VK_RENKU_surface 1

#ifdef __cplusplus
class BView;
#else
typedef struct BView BView;
#endif

#define VK_RENKU_SURFACE_SPEC_VERSION		1
#define VK_RENKU_SURFACE_EXTENSION_NAME		VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME

#define VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_RENKU ((VkStructureType)1000734000)

typedef VkFlags VkSurfaceCreateFlagsRENKU;

typedef struct VkSurfaceCreateInfoRENKU {
	VkStructureType				sType;
	const void*					pNext;
	VkSurfaceCreateFlagsRENKU	flags;
	BView*						pView;
} VkSurfaceCreateInfoRENKU;

typedef VkResult (VKAPI_PTR *PFN_vkCreateSurfaceRENKU)(VkInstance instance,
	const VkSurfaceCreateInfoRENKU* pCreateInfo,
	const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface);

#ifndef VK_NO_PROTOTYPES
#ifndef VK_ONLY_EXPORTED_PROTOTYPES
/* A headless surface carrying the view: the layer shows it. */
static inline VkResult
vkCreateSurfaceRENKU(VkInstance instance,
	const VkSurfaceCreateInfoRENKU* pCreateInfo,
	const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface)
{
	PFN_vkCreateHeadlessSurfaceEXT createHeadlessSurface
		= (PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(instance,
			"vkCreateHeadlessSurfaceEXT");
	VkHeadlessSurfaceCreateInfoEXT headless;
	if (createHeadlessSurface == NULL)
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	headless.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
	headless.pNext = pCreateInfo;
	headless.flags = 0;
	return createHeadlessSurface(instance, &headless, pAllocator, pSurface);
}
#endif
#endif

#ifdef __cplusplus
}
#endif

#endif /* VULKAN_RENKU_H_ */
