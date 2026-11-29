/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// VK_LAYER_VOS_view_surface: Vulkan frames in a BView, over the system's
// unmodified loader and drivers.
//
// A program makes a VK_EXT_headless_surface with a VkSurfaceCreateInfoRENKU
// (the view) chained to it (vulkan_renku.h's vkCreateSurfaceRENKU does
// that). The layer takes the view off the chain and lets the driver make
// the surface and, later, its swapchains: they are the driver's own. What
// the layer adds is the view: the surface's extent is the view's size,
// swapchain images can be copied from, and every present first copies the
// image into a host-visible buffer, after the program's semaphores, and
// shows it in the view, then hands the present to the driver behind a
// semaphore of its own.
//
// The view presenter (libvos_view_present.so) is opened on the first view
// surface, so programs that never make one never load libbe.

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <vulkan/vulkan_renku.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ViewPresenter.h"


#define LAYER_NAME "VK_LAYER_VOS_view_surface"
#define EXPORT extern "C" __attribute__((visibility("default")))

static const char* kPresenterLibrary = "libvos_view_present.so";
// Semaphores a present hands to the driver, used in turn.
static const uint32_t kPresentSemaphores = 8;


// #pragma mark - the view presenter, opened on demand


struct PresenterApi {
	bool loaded;
	vos_view_presenter* (*create)(void*);
	void (*destroy)(vos_view_presenter*);
	int (*size)(vos_view_presenter*, uint32_t*, uint32_t*);
	uint64_t (*refresh)(vos_view_presenter*);
	void* (*begin)(vos_view_presenter*, uint32_t, uint32_t, uint32_t*);
	void (*show)(vos_view_presenter*);
};

static PresenterApi sPresenter;
static std::mutex sPresenterLock;


static bool
load_presenter()
{
	std::lock_guard<std::mutex> lock(sPresenterLock);
	if (sPresenter.loaded)
		return true;
	void* library = dlopen(kPresenterLibrary, RTLD_NOW | RTLD_LOCAL);
	if (library == NULL) {
		fprintf(stderr, LAYER_NAME ": %s\n", dlerror());
		return false;
	}
#define RESOLVE(field, name) \
	*(void**)&sPresenter.field = dlsym(library, name)
	RESOLVE(create, "vos_view_presenter_create");
	RESOLVE(destroy, "vos_view_presenter_destroy");
	RESOLVE(size, "vos_view_presenter_size");
	RESOLVE(refresh, "vos_view_presenter_refresh_interval");
	RESOLVE(begin, "vos_view_presenter_begin");
	RESOLVE(show, "vos_view_presenter_show");
#undef RESOLVE
	if (sPresenter.create == NULL || sPresenter.destroy == NULL
		|| sPresenter.size == NULL || sPresenter.refresh == NULL
		|| sPresenter.begin == NULL || sPresenter.show == NULL) {
		fprintf(stderr, LAYER_NAME ": %s is incomplete\n", kPresenterLibrary);
		dlclose(library);
		return false;
	}
	sPresenter.loaded = true;
	return true;
}


// #pragma mark - state


// Dispatchable handles start with the loader's dispatch table pointer;
// handles of one instance (or one device and its queues) share it.
static void*
dispatch_key(const void* handle)
{
	return *(void* const*)handle;
}


struct InstanceData {
	VkInstance instance;
	PFN_vkGetInstanceProcAddr next;
	PFN_vkDestroyInstance DestroyInstance;
	PFN_vkCreateHeadlessSurfaceEXT CreateHeadlessSurfaceEXT;
	PFN_vkDestroySurfaceKHR DestroySurfaceKHR;
	PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
	PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR
		GetPhysicalDeviceSurfaceCapabilitiesKHR;
	PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR
		GetPhysicalDeviceSurfaceCapabilities2KHR;
	PFN_vkGetPhysicalDeviceSurfaceFormatsKHR GetPhysicalDeviceSurfaceFormatsKHR;
	PFN_vkGetPhysicalDeviceSurfaceFormats2KHR GetPhysicalDeviceSurfaceFormats2KHR;
	PFN_vkGetPhysicalDeviceSurfacePresentModesKHR
		GetPhysicalDeviceSurfacePresentModesKHR;
};

struct DeviceData {
	VkDevice device;
	VkPhysicalDevice physicalDevice;
	InstanceData* instance;
	PFN_vkGetDeviceProcAddr next;
	PFN_vkSetDeviceLoaderData setLoaderData;

	PFN_vkDestroyDevice DestroyDevice;
	PFN_vkGetDeviceQueue GetDeviceQueue;
	PFN_vkGetDeviceQueue2 GetDeviceQueue2;
	PFN_vkQueueSubmit QueueSubmit;
	PFN_vkCreateBuffer CreateBuffer;
	PFN_vkDestroyBuffer DestroyBuffer;
	PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
	PFN_vkAllocateMemory AllocateMemory;
	PFN_vkFreeMemory FreeMemory;
	PFN_vkBindBufferMemory BindBufferMemory;
	PFN_vkMapMemory MapMemory;
	PFN_vkInvalidateMappedMemoryRanges InvalidateMappedMemoryRanges;
	PFN_vkCreateCommandPool CreateCommandPool;
	PFN_vkDestroyCommandPool DestroyCommandPool;
	PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
	PFN_vkBeginCommandBuffer BeginCommandBuffer;
	PFN_vkEndCommandBuffer EndCommandBuffer;
	PFN_vkResetCommandBuffer ResetCommandBuffer;
	PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
	PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
	PFN_vkCreateFence CreateFence;
	PFN_vkDestroyFence DestroyFence;
	PFN_vkWaitForFences WaitForFences;
	PFN_vkResetFences ResetFences;
	PFN_vkCreateSemaphore CreateSemaphore;
	PFN_vkDestroySemaphore DestroySemaphore;
	PFN_vkCreateSwapchainKHR CreateSwapchainKHR;
	PFN_vkDestroySwapchainKHR DestroySwapchainKHR;
	PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR;
	PFN_vkQueuePresentKHR QueuePresentKHR;

	std::unordered_map<VkQueue, uint32_t> queueFamilies;
	// One present copies at a time on this device.
	std::mutex presentLock;
	VkSemaphore presentSemaphores[kPresentSemaphores];
	uint32_t nextSemaphore;
};

struct ViewSurface {
	vos_view_presenter* presenter;
};

// Frames on their way to the view at once.
static const uint32_t kFrameSlots = 2;

struct FrameSlot {
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	void* map = NULL;
	bool coherent = false;
	VkFence fence = VK_NULL_HANDLE;
	VkCommandBuffer command = VK_NULL_HANDLE;
	// Copied into or shown from: not to be recorded into.
	bool busy = false;
};

struct Swapchain {
	DeviceData* device;
	ViewSurface* surface;
	VkExtent2D extent;
	VkPresentModeKHR mode;
	std::vector<VkImage> images;
	// The copies' command buffers come from one pool, on the family of the
	// queue that presents.
	uint32_t commandFamily;
	VkCommandPool commandPool = VK_NULL_HANDLE;
	FrameSlot slots[kFrameSlots];
	// FIFO: when the last frame was presented, in microseconds.
	uint64_t lastPresent = 0;

	// The worker (present_worker) and what it is handed.
	std::thread worker;
	std::mutex lock;
	std::condition_variable wake;
	std::deque<uint32_t> queued;
	bool quit = false;
};


static std::mutex sLock;
static std::unordered_map<void*, InstanceData*> sInstances;
static std::unordered_map<void*, DeviceData*> sDevices;
static std::unordered_map<VkSurfaceKHR, ViewSurface*> sSurfaces;
static std::unordered_map<VkSwapchainKHR, Swapchain*> sSwapchains;


static InstanceData*
instance_data(const void* handle)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto found = sInstances.find(dispatch_key(handle));
	return found != sInstances.end() ? found->second : NULL;
}


static DeviceData*
device_data(const void* handle)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto found = sDevices.find(dispatch_key(handle));
	return found != sDevices.end() ? found->second : NULL;
}


static ViewSurface*
view_surface(VkSurfaceKHR surface)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto found = sSurfaces.find(surface);
	return found != sSurfaces.end() ? found->second : NULL;
}


static Swapchain*
swapchain_data(VkSwapchainKHR swapchain)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto found = sSwapchains.find(swapchain);
	return found != sSwapchains.end() ? found->second : NULL;
}


static uint64_t
now_us()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
}


// #pragma mark - present timing (VOS_VIEW_SURFACE_STATS=1)


enum PresentStage {
	STAGE_RECORD,		// recording the copies
	STAGE_GPU_COPY,		// the worker waiting for a copy to finish
	STAGE_CPU_COPY,		// invalidate and copy into the bitmap
	STAGE_PACING,		// FIFO's wait for the next refresh
	STAGE_SHOW,			// the view presenter: lock, SetViewBitmap, Sync
	STAGE_DRIVER,		// the driver's own present
	STAGE_COUNT
};

static const char* const kStageNames[STAGE_COUNT] = {
	"record", "gpu-copy", "cpu-copy", "pacing", "show", "driver"
};

struct PresentStats {
	bool enabled;
	uint64_t windowStart;
	uint32_t presents;
	uint64_t stage[STAGE_COUNT];
};

static PresentStats sStats;
static std::once_flag sStatsOnce;
static std::mutex sStatsLock;


static bool
stats_enabled()
{
	std::call_once(sStatsOnce, [] {
		const char* value = getenv("VOS_VIEW_SURFACE_STATS");
		sStats.enabled = value != NULL && atoi(value) != 0;
	});
	return sStats.enabled;
}


static void
stats_add(PresentStage stage, uint64_t since)
{
	if (!stats_enabled())
		return;
	uint64_t spent = now_us() - since;
	std::lock_guard<std::mutex> lock(sStatsLock);
	sStats.stage[stage] += spent;
}


static void
stats_present_done()
{
	if (!stats_enabled())
		return;
	std::lock_guard<std::mutex> lock(sStatsLock);
	uint64_t now = now_us();
	if (sStats.windowStart == 0)
		sStats.windowStart = now;
	sStats.presents++;
	uint64_t elapsed = now - sStats.windowStart;
	if (elapsed < 1000000)
		return;
	char line[256];
	int length = snprintf(line, sizeof(line), LAYER_NAME ": %.1f presents/s,"
		" ms per present:", sStats.presents * 1e6 / (double)elapsed);
	for (int i = 0; i < STAGE_COUNT && length < (int)sizeof(line); i++) {
		length += snprintf(line + length, sizeof(line) - length, " %s %.2f",
			kStageNames[i],
			sStats.stage[i] / 1000.0 / std::max(sStats.presents, 1u));
	}
	fprintf(stderr, "%s\n", line);
	sStats.windowStart = now;
	sStats.presents = 0;
	memset(sStats.stage, 0, sizeof(sStats.stage));
}


// #pragma mark - instance


static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateInstance(const VkInstanceCreateInfo* createInfo,
	const VkAllocationCallbacks* allocator, VkInstance* instance)
{
	VkLayerInstanceCreateInfo* chain
		= (VkLayerInstanceCreateInfo*)createInfo->pNext;
	while (chain != NULL
		&& !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO
			&& chain->function == VK_LAYER_LINK_INFO))
		chain = (VkLayerInstanceCreateInfo*)chain->pNext;
	if (chain == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	PFN_vkGetInstanceProcAddr next
		= chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
	PFN_vkCreateInstance createInstance
		= (PFN_vkCreateInstance)next(VK_NULL_HANDLE, "vkCreateInstance");
	if (createInstance == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	VkResult result = createInstance(createInfo, allocator, instance);
	if (result != VK_SUCCESS)
		return result;

	InstanceData* data = new InstanceData();
	data->instance = *instance;
	data->next = next;
#define GET(name) data->name = (PFN_vk##name)next(*instance, "vk" #name)
	GET(DestroyInstance);
	GET(CreateHeadlessSurfaceEXT);
	GET(DestroySurfaceKHR);
	GET(GetPhysicalDeviceMemoryProperties);
	GET(GetPhysicalDeviceSurfaceCapabilitiesKHR);
	GET(GetPhysicalDeviceSurfaceCapabilities2KHR);
	GET(GetPhysicalDeviceSurfaceFormatsKHR);
	GET(GetPhysicalDeviceSurfaceFormats2KHR);
	GET(GetPhysicalDeviceSurfacePresentModesKHR);
#undef GET

	std::lock_guard<std::mutex> lock(sLock);
	sInstances[dispatch_key(*instance)] = data;
	return VK_SUCCESS;
}


static VKAPI_ATTR void VKAPI_CALL
layer_DestroyInstance(VkInstance instance,
	const VkAllocationCallbacks* allocator)
{
	if (instance == VK_NULL_HANDLE)
		return;
	InstanceData* data = instance_data(instance);
	if (data == NULL)
		return;
	data->DestroyInstance(instance, allocator);
	std::lock_guard<std::mutex> lock(sLock);
	sInstances.erase(dispatch_key(instance));
	delete data;
}


// A headless surface; with a VkSurfaceCreateInfoRENKU in the chain, the
// layer shows its swapchains in that view.
static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateHeadlessSurfaceEXT(VkInstance instance,
	const VkHeadlessSurfaceCreateInfoEXT* createInfo,
	const VkAllocationCallbacks* allocator, VkSurfaceKHR* surface)
{
	InstanceData* data = instance_data(instance);
	if (data == NULL || data->CreateHeadlessSurfaceEXT == NULL)
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	// The view's create info, which vkCreateSurfaceRENKU chains first.
	const VkSurfaceCreateInfoRENKU* view = NULL;
	for (const VkBaseInStructure* s
			= (const VkBaseInStructure*)createInfo->pNext;
			s != NULL; s = s->pNext) {
		if (s->sType == VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_RENKU) {
			view = (const VkSurfaceCreateInfoRENKU*)s;
			break;
		}
	}
	if (view == NULL)
		return data->CreateHeadlessSurfaceEXT(instance, createInfo, allocator,
			surface);
	if (view->pView == NULL || !load_presenter())
		return VK_ERROR_INITIALIZATION_FAILED;

	// The driver does not know the view's structure: take it off the
	// chain when it is first. Further down, drivers skip a structure they
	// do not know.
	VkHeadlessSurfaceCreateInfoEXT headless = *createInfo;
	if (createInfo->pNext == (const void*)view)
		headless.pNext = view->pNext;

	vos_view_presenter* presenter = sPresenter.create(view->pView);
	if (presenter == NULL)
		return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
	VkResult result = data->CreateHeadlessSurfaceEXT(instance, &headless,
		allocator, surface);
	if (result != VK_SUCCESS) {
		sPresenter.destroy(presenter);
		return result;
	}

	ViewSurface* surfaceData = new ViewSurface();
	surfaceData->presenter = presenter;
	std::lock_guard<std::mutex> lock(sLock);
	sSurfaces[*surface] = surfaceData;
	return VK_SUCCESS;
}


// For a program that asks for the function by name instead of using the
// header's inline one.
static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateSurfaceRENKU(VkInstance instance,
	const VkSurfaceCreateInfoRENKU* createInfo,
	const VkAllocationCallbacks* allocator, VkSurfaceKHR* surface)
{
	VkHeadlessSurfaceCreateInfoEXT headless = {};
	headless.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
	headless.pNext = createInfo;
	return layer_CreateHeadlessSurfaceEXT(instance, &headless, allocator,
		surface);
}


static VKAPI_ATTR void VKAPI_CALL
layer_DestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
	const VkAllocationCallbacks* allocator)
{
	if (surface == VK_NULL_HANDLE)
		return;
	ViewSurface* data = NULL;
	{
		std::lock_guard<std::mutex> lock(sLock);
		auto found = sSurfaces.find(surface);
		if (found != sSurfaces.end()) {
			data = found->second;
			sSurfaces.erase(found);
		}
	}
	if (data != NULL) {
		sPresenter.destroy(data->presenter);
		delete data;
	}
	InstanceData* instanceData = instance_data(instance);
	if (instanceData != NULL && instanceData->DestroySurfaceKHR != NULL)
		instanceData->DestroySurfaceKHR(instance, surface, allocator);
}


// The driver's capabilities, with the view's size as the current extent
// and images that can be copied from.
static void
view_capabilities(ViewSurface* surface, VkSurfaceCapabilitiesKHR* caps)
{
	uint32_t width = 0, height = 0;
	if (sPresenter.size(surface->presenter, &width, &height) == 0) {
		caps->currentExtent = { std::max(width, 1u), std::max(height, 1u) };
	} else
		caps->currentExtent = { UINT32_MAX, UINT32_MAX };
	caps->minImageCount = std::max(caps->minImageCount, 2u);
	caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* caps)
{
	InstanceData* data = instance_data(physicalDevice);
	if (data == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	VkResult result = data->GetPhysicalDeviceSurfaceCapabilitiesKHR(
		physicalDevice, surface, caps);
	ViewSurface* view = view_surface(surface);
	if (result == VK_SUCCESS && view != NULL)
		view_capabilities(view, caps);
	return result;
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR* info,
	VkSurfaceCapabilities2KHR* caps)
{
	InstanceData* data = instance_data(physicalDevice);
	if (data == NULL || data->GetPhysicalDeviceSurfaceCapabilities2KHR == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	VkResult result = data->GetPhysicalDeviceSurfaceCapabilities2KHR(
		physicalDevice, info, caps);
	ViewSurface* view = view_surface(info->surface);
	if (result == VK_SUCCESS && view != NULL)
		view_capabilities(view, &caps->surfaceCapabilities);
	return result;
}


// What a BBitmap of B_RGB32 holds: B, G, R, A.
static bool
view_format(VkFormat format)
{
	return format == VK_FORMAT_B8G8R8A8_UNORM
		|| format == VK_FORMAT_B8G8R8A8_SRGB;
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface, uint32_t* count, VkSurfaceFormatKHR* formats)
{
	InstanceData* data = instance_data(physicalDevice);
	if (data == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (view_surface(surface) == NULL) {
		return data->GetPhysicalDeviceSurfaceFormatsKHR(physicalDevice,
			surface, count, formats);
	}
	uint32_t all = 0;
	VkResult result = data->GetPhysicalDeviceSurfaceFormatsKHR(physicalDevice,
		surface, &all, NULL);
	if (result != VK_SUCCESS)
		return result;
	std::vector<VkSurfaceFormatKHR> list(all);
	result = data->GetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface,
		&all, list.data());
	if (result < 0)
		return result;
	list.resize(all);
	list.erase(std::remove_if(list.begin(), list.end(),
		[](const VkSurfaceFormatKHR& f) {
			return !view_format(f.format)
				|| f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
		}), list.end());
	if (formats == NULL) {
		*count = (uint32_t)list.size();
		return VK_SUCCESS;
	}
	uint32_t n = std::min(*count, (uint32_t)list.size());
	memcpy(formats, list.data(), n * sizeof(VkSurfaceFormatKHR));
	*count = n;
	return n < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR* info, uint32_t* count,
	VkSurfaceFormat2KHR* formats)
{
	InstanceData* data = instance_data(physicalDevice);
	if (data == NULL || data->GetPhysicalDeviceSurfaceFormats2KHR == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (view_surface(info->surface) == NULL) {
		return data->GetPhysicalDeviceSurfaceFormats2KHR(physicalDevice, info,
			count, formats);
	}
	// The plain list, filtered, in the extended structures.
	uint32_t n = 0;
	VkResult result = layer_GetPhysicalDeviceSurfaceFormatsKHR(physicalDevice,
		info->surface, &n, NULL);
	if (result != VK_SUCCESS)
		return result;
	std::vector<VkSurfaceFormatKHR> list(n);
	result = layer_GetPhysicalDeviceSurfaceFormatsKHR(physicalDevice,
		info->surface, &n, list.data());
	if (result < 0)
		return result;
	if (formats == NULL) {
		*count = n;
		return VK_SUCCESS;
	}
	uint32_t m = std::min(*count, n);
	for (uint32_t i = 0; i < m; i++)
		formats[i].surfaceFormat = list[i];
	*count = m;
	return m < n ? VK_INCOMPLETE : VK_SUCCESS;
}


// The layer presents into the view itself, so it offers the modes it
// implements whatever the driver's headless surface has (Venus's has FIFO
// only): FIFO is paced to the screen's refresh, MAILBOX and IMMEDIATE are
// not. The driver's swapchain is always FIFO, which every surface has.
static const VkPresentModeKHR kViewPresentModes[] = {
	VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR,
	VK_PRESENT_MODE_IMMEDIATE_KHR
};


static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface, uint32_t* count, VkPresentModeKHR* modes)
{
	if (view_surface(surface) == NULL) {
		InstanceData* data = instance_data(physicalDevice);
		if (data == NULL || data->GetPhysicalDeviceSurfacePresentModesKHR == NULL)
			return VK_ERROR_INITIALIZATION_FAILED;
		return data->GetPhysicalDeviceSurfacePresentModesKHR(physicalDevice,
			surface, count, modes);
	}
	const uint32_t total
		= sizeof(kViewPresentModes) / sizeof(kViewPresentModes[0]);
	if (modes == NULL) {
		*count = total;
		return VK_SUCCESS;
	}
	uint32_t n = std::min(*count, total);
	memcpy(modes, kViewPresentModes, n * sizeof(VkPresentModeKHR));
	*count = n;
	return n < total ? VK_INCOMPLETE : VK_SUCCESS;
}


// #pragma mark - device


static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateDevice(VkPhysicalDevice physicalDevice,
	const VkDeviceCreateInfo* createInfo,
	const VkAllocationCallbacks* allocator, VkDevice* device)
{
	VkLayerDeviceCreateInfo* link = (VkLayerDeviceCreateInfo*)createInfo->pNext;
	while (link != NULL
		&& !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
			&& link->function == VK_LAYER_LINK_INFO))
		link = (VkLayerDeviceCreateInfo*)link->pNext;
	VkLayerDeviceCreateInfo* callback
		= (VkLayerDeviceCreateInfo*)createInfo->pNext;
	while (callback != NULL
		&& !(callback->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
			&& callback->function == VK_LOADER_DATA_CALLBACK))
		callback = (VkLayerDeviceCreateInfo*)callback->pNext;
	InstanceData* instance = instance_data(physicalDevice);
	if (link == NULL || callback == NULL || instance == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	PFN_vkGetInstanceProcAddr nextInstance
		= link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	PFN_vkGetDeviceProcAddr nextDevice
		= link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
	link->u.pLayerInfo = link->u.pLayerInfo->pNext;
	PFN_vkCreateDevice createDevice = (PFN_vkCreateDevice)nextInstance(
		instance->instance, "vkCreateDevice");
	if (createDevice == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	VkResult result = createDevice(physicalDevice, createInfo, allocator,
		device);
	if (result != VK_SUCCESS)
		return result;

	DeviceData* data = new DeviceData();
	data->device = *device;
	data->physicalDevice = physicalDevice;
	data->instance = instance;
	data->next = nextDevice;
	data->setLoaderData = callback->u.pfnSetDeviceLoaderData;
#define GET(name) data->name = (PFN_vk##name)nextDevice(*device, "vk" #name)
	GET(DestroyDevice);
	GET(GetDeviceQueue);
	GET(GetDeviceQueue2);
	GET(QueueSubmit);
	GET(CreateBuffer);
	GET(DestroyBuffer);
	GET(GetBufferMemoryRequirements);
	GET(AllocateMemory);
	GET(FreeMemory);
	GET(BindBufferMemory);
	GET(MapMemory);
	GET(InvalidateMappedMemoryRanges);
	GET(CreateCommandPool);
	GET(DestroyCommandPool);
	GET(AllocateCommandBuffers);
	GET(BeginCommandBuffer);
	GET(EndCommandBuffer);
	GET(ResetCommandBuffer);
	GET(CmdPipelineBarrier);
	GET(CmdCopyImageToBuffer);
	GET(CreateFence);
	GET(DestroyFence);
	GET(WaitForFences);
	GET(ResetFences);
	GET(CreateSemaphore);
	GET(DestroySemaphore);
	GET(CreateSwapchainKHR);
	GET(DestroySwapchainKHR);
	GET(GetSwapchainImagesKHR);
	GET(QueuePresentKHR);
#undef GET

	VkSemaphoreCreateInfo sci = {};
	sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	for (uint32_t i = 0; i < kPresentSemaphores; i++)
		data->CreateSemaphore(*device, &sci, NULL, &data->presentSemaphores[i]);

	std::lock_guard<std::mutex> lock(sLock);
	sDevices[dispatch_key(*device)] = data;
	return VK_SUCCESS;
}


static VKAPI_ATTR void VKAPI_CALL
layer_DestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator)
{
	if (device == VK_NULL_HANDLE)
		return;
	DeviceData* data = device_data(device);
	if (data == NULL)
		return;
	for (uint32_t i = 0; i < kPresentSemaphores; i++)
		data->DestroySemaphore(device, data->presentSemaphores[i], NULL);
	data->DestroyDevice(device, allocator);
	std::lock_guard<std::mutex> lock(sLock);
	sDevices.erase(dispatch_key(device));
	delete data;
}


static VKAPI_ATTR void VKAPI_CALL
layer_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index,
	VkQueue* queue)
{
	DeviceData* data = device_data(device);
	data->GetDeviceQueue(device, family, index, queue);
	if (*queue != VK_NULL_HANDLE) {
		std::lock_guard<std::mutex> lock(sLock);
		data->queueFamilies[*queue] = family;
	}
}


static VKAPI_ATTR void VKAPI_CALL
layer_GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info,
	VkQueue* queue)
{
	DeviceData* data = device_data(device);
	data->GetDeviceQueue2(device, info, queue);
	if (*queue != VK_NULL_HANDLE) {
		std::lock_guard<std::mutex> lock(sLock);
		data->queueFamilies[*queue] = info->queueFamilyIndex;
	}
}


// #pragma mark - swapchain


static int32_t
memory_type(DeviceData* device, uint32_t bits, VkMemoryPropertyFlags wanted,
	VkMemoryPropertyFlags* got)
{
	VkPhysicalDeviceMemoryProperties props;
	device->instance->GetPhysicalDeviceMemoryProperties(device->physicalDevice,
		&props);
	for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
		if ((bits & (1u << i)) != 0
			&& (props.memoryTypes[i].propertyFlags & wanted) == wanted) {
			*got = props.memoryTypes[i].propertyFlags;
			return (int32_t)i;
		}
	}
	return -1;
}


// One frame's way to the view: a host-visible buffer the present's copy
// writes, the fence that says it has, and the command buffer that does it.
static VkResult
create_slot(Swapchain* chain, FrameSlot& slot)
{
	DeviceData* data = chain->device;
	VkDevice device = data->device;
	VkBufferCreateInfo bci = {};
	bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bci.size = (VkDeviceSize)chain->extent.width * chain->extent.height * 4;
	bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	VkResult result = data->CreateBuffer(device, &bci, NULL, &slot.buffer);
	if (result != VK_SUCCESS)
		return result;
	VkMemoryRequirements req;
	data->GetBufferMemoryRequirements(device, slot.buffer, &req);
	VkMemoryPropertyFlags flags = 0;
	int32_t type = memory_type(data, req.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
		&flags);
	if (type < 0) {
		type = memory_type(data, req.memoryTypeBits,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &flags);
	}
	if (type < 0)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	VkMemoryAllocateInfo mai = {};
	mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = (uint32_t)type;
	result = data->AllocateMemory(device, &mai, NULL, &slot.memory);
	if (result == VK_SUCCESS)
		result = data->BindBufferMemory(device, slot.buffer, slot.memory, 0);
	if (result == VK_SUCCESS) {
		result = data->MapMemory(device, slot.memory, 0, VK_WHOLE_SIZE, 0,
			&slot.map);
	}
	slot.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	if (result != VK_SUCCESS)
		return result;
	VkFenceCreateInfo fci = {};
	fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	return data->CreateFence(device, &fci, NULL, &slot.fence);
}


static void
destroy_slot(DeviceData* data, FrameSlot& slot)
{
	VkDevice device = data->device;
	if (slot.fence != VK_NULL_HANDLE)
		data->DestroyFence(device, slot.fence, NULL);
	if (slot.buffer != VK_NULL_HANDLE)
		data->DestroyBuffer(device, slot.buffer, NULL);
	if (slot.memory != VK_NULL_HANDLE)
		data->FreeMemory(device, slot.memory, NULL);
}


// The copied frame of `slot` into the view.
static void
show_slot(Swapchain* chain, FrameSlot& slot)
{
	DeviceData* device = chain->device;
	uint64_t start = now_us();
	if (!slot.coherent) {
		VkMappedMemoryRange range = {};
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = slot.memory;
		range.size = VK_WHOLE_SIZE;
		device->InvalidateMappedMemoryRanges(device->device, 1, &range);
	}
	vos_view_presenter* presenter = chain->surface->presenter;
	uint32_t stride = 0;
	uint8_t* bits = (uint8_t*)sPresenter.begin(presenter, chain->extent.width,
		chain->extent.height, &stride);
	if (bits == NULL)
		return;
	const uint8_t* source = (const uint8_t*)slot.map;
	const size_t row = (size_t)chain->extent.width * 4;
	if (stride == row)
		memcpy(bits, source, row * chain->extent.height);
	else {
		for (uint32_t y = 0; y < chain->extent.height; y++)
			memcpy(bits + (size_t)y * stride, source + y * row, row);
	}
	stats_add(STAGE_CPU_COPY, start);

	start = now_us();
	sPresenter.show(presenter);
	stats_add(STAGE_SHOW, start);
}


// The swapchain's worker: waits for each frame's copy, copies it into the
// view's bitmap and shows it, off the program's presenting thread, so the
// program renders the next frame meanwhile.
static void
present_worker(Swapchain* chain)
{
	DeviceData* device = chain->device;
	std::unique_lock<std::mutex> lock(chain->lock);
	while (true) {
		chain->wake.wait(lock, [chain] {
			return chain->quit || !chain->queued.empty();
		});
		if (chain->queued.empty())
			break;
		uint32_t index = chain->queued.front();
		chain->queued.pop_front();
		FrameSlot& slot = chain->slots[index];
		lock.unlock();

		uint64_t start = now_us();
		device->WaitForFences(device->device, 1, &slot.fence, VK_TRUE,
			UINT64_MAX);
		stats_add(STAGE_GPU_COPY, start);
		show_slot(chain, slot);

		lock.lock();
		slot.busy = false;
		chain->wake.notify_all();
	}
}


static void
release_swapchain(Swapchain* chain)
{
	DeviceData* device = chain->device;
	if (chain->worker.joinable()) {
		{
			std::lock_guard<std::mutex> lock(chain->lock);
			chain->quit = true;
		}
		chain->wake.notify_all();
		// The worker shows what is queued first: the last frame stays.
		chain->worker.join();
	}
	if (chain->commandPool != VK_NULL_HANDLE)
		device->DestroyCommandPool(device->device, chain->commandPool, NULL);
	for (FrameSlot& slot : chain->slots)
		destroy_slot(device, slot);
	delete chain;
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateSwapchainKHR(VkDevice device,
	const VkSwapchainCreateInfoKHR* createInfo,
	const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
	DeviceData* data = device_data(device);
	if (data == NULL || data->CreateSwapchainKHR == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	ViewSurface* surface = view_surface(createInfo->surface);
	if (surface == NULL) {
		return data->CreateSwapchainKHR(device, createInfo, allocator,
			swapchain);
	}
	if (!view_format(createInfo->imageFormat))
		return VK_ERROR_FORMAT_NOT_SUPPORTED;

	// The driver's swapchain, with images the present can copy from.
	VkSwapchainCreateInfoKHR info = *createInfo;
	info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	// The program's mode is the layer's to implement (kViewPresentModes).
	info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	VkResult result = data->CreateSwapchainKHR(device, &info, allocator,
		swapchain);
	if (result != VK_SUCCESS)
		return result;

	Swapchain* chain = new Swapchain();
	chain->device = data;
	chain->surface = surface;
	chain->extent = createInfo->imageExtent;
	chain->mode = createInfo->presentMode;
	chain->commandFamily = UINT32_MAX;

	uint32_t count = 0;
	data->GetSwapchainImagesKHR(device, *swapchain, &count, NULL);
	chain->images.resize(count);
	data->GetSwapchainImagesKHR(device, *swapchain, &count,
		chain->images.data());

	for (FrameSlot& slot : chain->slots) {
		result = create_slot(chain, slot);
		if (result != VK_SUCCESS)
			break;
	}
	if (result != VK_SUCCESS) {
		data->DestroySwapchainKHR(device, *swapchain, allocator);
		release_swapchain(chain);
		return result;
	}
	chain->worker = std::thread(present_worker, chain);

	std::lock_guard<std::mutex> lock(sLock);
	sSwapchains[*swapchain] = chain;
	return VK_SUCCESS;
}


static VKAPI_ATTR void VKAPI_CALL
layer_DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
	const VkAllocationCallbacks* allocator)
{
	if (swapchain == VK_NULL_HANDLE)
		return;
	DeviceData* data = device_data(device);
	if (data == NULL)
		return;
	Swapchain* chain = NULL;
	{
		std::lock_guard<std::mutex> lock(sLock);
		auto found = sSwapchains.find(swapchain);
		if (found != sSwapchains.end()) {
			chain = found->second;
			sSwapchains.erase(found);
		}
	}
	if (chain != NULL) {
		std::lock_guard<std::mutex> lock(data->presentLock);
		release_swapchain(chain);
	}
	// The view keeps the last frame: a new swapchain shows no gap.
	if (data->DestroySwapchainKHR != NULL)
		data->DestroySwapchainKHR(device, swapchain, allocator);
}


// The command buffers the presents record into, on `family`.
static VkResult
copy_commands(Swapchain* chain, uint32_t family)
{
	DeviceData* device = chain->device;
	if (chain->commandPool != VK_NULL_HANDLE && chain->commandFamily == family)
		return VK_SUCCESS;
	if (chain->commandPool != VK_NULL_HANDLE) {
		device->DestroyCommandPool(device->device, chain->commandPool, NULL);
		chain->commandPool = VK_NULL_HANDLE;
	}
	VkCommandPoolCreateInfo cpci = {};
	cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = family;
	VkResult result = device->CreateCommandPool(device->device, &cpci, NULL,
		&chain->commandPool);
	if (result != VK_SUCCESS)
		return result;
	VkCommandBuffer commands[kFrameSlots];
	VkCommandBufferAllocateInfo cbai = {};
	cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cbai.commandPool = chain->commandPool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = kFrameSlots;
	result = device->AllocateCommandBuffers(device->device, &cbai, commands);
	if (result != VK_SUCCESS)
		return result;
	for (uint32_t i = 0; i < kFrameSlots; i++) {
		// A command buffer this layer made still needs the loader's
		// dispatch.
		device->setLoaderData(device->device, commands[i]);
		chain->slots[i].command = commands[i];
	}
	chain->commandFamily = family;
	return VK_SUCCESS;
}


static void
image_barrier(DeviceData* device, VkCommandBuffer command, VkImage image,
	VkImageLayout from, VkImageLayout to, VkAccessFlags srcAccess,
	VkAccessFlags dstAccess)
{
	VkImageMemoryBarrier barrier = {};
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = srcAccess;
	barrier.dstAccessMask = dstAccess;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	device->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
}


// Record the copy of image `index` into `slot`'s buffer.
static VkResult
record_copy(Swapchain* chain, FrameSlot& slot, uint32_t index)
{
	DeviceData* device = chain->device;
	VkImage image = chain->images[index];
	VkCommandBuffer command = slot.command;
	device->ResetCommandBuffer(command, 0);
	VkCommandBufferBeginInfo begin = {};
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	device->BeginCommandBuffer(command, &begin);
	image_barrier(device, command, image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT,
		VK_ACCESS_TRANSFER_READ_BIT);
	VkBufferImageCopy region = {};
	region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.imageExtent = { chain->extent.width, chain->extent.height, 1 };
	device->CmdCopyImageToBuffer(command, image,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.buffer, 1, &region);
	// Back to what the program left it in, for the driver's present.
	image_barrier(device, command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0);
	VkBufferMemoryBarrier host = {};
	host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	host.buffer = slot.buffer;
	host.size = VK_WHOLE_SIZE;
	device->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &host, 0, NULL);
	return device->EndCommandBuffer(command);
}


// A free slot of `chain`, waiting for the worker to free one when both are
// in use: at most two frames are on their way to the view.
static uint32_t
take_slot(Swapchain* chain)
{
	std::unique_lock<std::mutex> lock(chain->lock);
	uint32_t found = UINT32_MAX;
	chain->wake.wait(lock, [chain, &found] {
		for (uint32_t i = 0; i < kFrameSlots; i++) {
			if (!chain->slots[i].busy) {
				found = i;
				return true;
			}
		}
		return false;
	});
	chain->slots[found].busy = true;
	return found;
}


static void
release_slot(Swapchain* chain, uint32_t slot)
{
	std::lock_guard<std::mutex> lock(chain->lock);
	chain->slots[slot].busy = false;
	chain->wake.notify_all();
}


static VKAPI_ATTR VkResult VKAPI_CALL
layer_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info)
{
	DeviceData* device = device_data(queue);
	if (device == NULL || device->QueuePresentKHR == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	std::vector<Swapchain*> chains(info->swapchainCount, NULL);
	bool ours = false;
	for (uint32_t i = 0; i < info->swapchainCount; i++) {
		chains[i] = swapchain_data(info->pSwapchains[i]);
		if (chains[i] != NULL)
			ours = true;
	}
	if (!ours)
		return device->QueuePresentKHR(queue, info);

	uint32_t family = 0;
	{
		std::lock_guard<std::mutex> lock(sLock);
		auto found = device->queueFamilies.find(queue);
		if (found != device->queueFamilies.end())
			family = found->second;
	}

	std::lock_guard<std::mutex> presentLock(device->presentLock);

	// FIFO: a frame per refresh, timed where the program presents.
	uint64_t start = now_us();
	for (Swapchain* chain : chains) {
		if (chain == NULL
			|| (chain->mode != VK_PRESENT_MODE_FIFO_KHR
				&& chain->mode != VK_PRESENT_MODE_FIFO_RELAXED_KHR))
			continue;
		uint64_t interval = sPresenter.refresh(chain->surface->presenter);
		uint64_t due = chain->lastPresent + interval;
		uint64_t now = now_us();
		if (chain->lastPresent != 0 && now < due) {
			struct timespec wait = { (time_t)((due - now) / 1000000),
				(long)((due - now) % 1000000) * 1000 };
			nanosleep(&wait, NULL);
		}
		chain->lastPresent = now_us();
	}
	stats_add(STAGE_PACING, start);

	// Each view swapchain's copy goes in a free slot. One submission per
	// slot (each has its fence for the worker); the first waits for the
	// program's semaphores, the last signals the semaphore the driver's
	// present waits on (the program's binary semaphores cannot be waited on
	// twice).
	start = now_us();
	struct Pending {
		Swapchain* chain;
		uint32_t slot;
	};
	std::vector<Pending> pending;
	for (uint32_t i = 0; i < info->swapchainCount; i++) {
		Swapchain* chain = chains[i];
		if (chain == NULL || info->pImageIndices[i] >= chain->images.size())
			continue;
		VkResult result = copy_commands(chain, family);
		if (result != VK_SUCCESS)
			return result;
		uint32_t slot = take_slot(chain);
		result = record_copy(chain, chain->slots[slot], info->pImageIndices[i]);
		if (result != VK_SUCCESS) {
			release_slot(chain, slot);
			return result;
		}
		device->ResetFences(device->device, 1, &chain->slots[slot].fence);
		pending.push_back({ chain, slot });
	}
	stats_add(STAGE_RECORD, start);

	VkSemaphore handOff
		= device->presentSemaphores[device->nextSemaphore++ % kPresentSemaphores];
	std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
	for (size_t i = 0; i < pending.size(); i++) {
		FrameSlot& slot = pending[i].chain->slots[pending[i].slot];
		VkSubmitInfo submit = {};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		if (i == 0) {
			submit.waitSemaphoreCount = info->waitSemaphoreCount;
			submit.pWaitSemaphores = info->pWaitSemaphores;
			submit.pWaitDstStageMask = stages.data();
		}
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &slot.command;
		if (i + 1 == pending.size()) {
			submit.signalSemaphoreCount = 1;
			submit.pSignalSemaphores = &handOff;
		}
		VkResult result = device->QueueSubmit(queue, 1, &submit, slot.fence);
		if (result != VK_SUCCESS) {
			for (size_t j = i; j < pending.size(); j++)
				release_slot(pending[j].chain, pending[j].slot);
			return result;
		}
	}

	// The worker takes it from here.
	for (const Pending& p : pending) {
		std::lock_guard<std::mutex> lock(p.chain->lock);
		p.chain->queued.push_back(p.slot);
		p.chain->wake.notify_all();
	}

	// The driver's own present, after the copies.
	VkPresentInfoKHR forward = *info;
	forward.waitSemaphoreCount = 1;
	forward.pWaitSemaphores = &handOff;
	std::vector<VkResult> results(info->swapchainCount, VK_SUCCESS);
	forward.pResults = results.data();
	start = now_us();
	VkResult result = device->QueuePresentKHR(queue, &forward);
	stats_add(STAGE_DRIVER, start);
	stats_present_done();

	// A view that changed size: the program should make a new swapchain.
	VkResult overall = result;
	for (uint32_t i = 0; i < info->swapchainCount; i++) {
		VkResult own = results[i];
		Swapchain* chain = chains[i];
		if (chain != NULL && own == VK_SUCCESS) {
			uint32_t width = 0, height = 0;
			if (sPresenter.size(chain->surface->presenter, &width, &height)
					== 0
				&& (width != chain->extent.width
					|| height != chain->extent.height))
				own = VK_SUBOPTIMAL_KHR;
		}
		if (info->pResults != NULL)
			info->pResults[i] = own;
		if (overall == VK_SUCCESS && own != VK_SUCCESS)
			overall = own;
	}
	return overall;
}


// #pragma mark - entry points


static PFN_vkVoidFunction
intercepted(const char* name)
{
#define ENTRY(fn) \
	if (strcmp(name, "vk" #fn) == 0) \
		return (PFN_vkVoidFunction)layer_##fn
	ENTRY(CreateInstance);
	ENTRY(DestroyInstance);
	ENTRY(CreateHeadlessSurfaceEXT);
	ENTRY(CreateSurfaceRENKU);
	ENTRY(DestroySurfaceKHR);
	ENTRY(GetPhysicalDeviceSurfaceCapabilitiesKHR);
	ENTRY(GetPhysicalDeviceSurfaceCapabilities2KHR);
	ENTRY(GetPhysicalDeviceSurfaceFormatsKHR);
	ENTRY(GetPhysicalDeviceSurfaceFormats2KHR);
	ENTRY(GetPhysicalDeviceSurfacePresentModesKHR);
	ENTRY(CreateDevice);
	ENTRY(DestroyDevice);
	ENTRY(GetDeviceQueue);
	ENTRY(GetDeviceQueue2);
	ENTRY(CreateSwapchainKHR);
	ENTRY(DestroySwapchainKHR);
	ENTRY(QueuePresentKHR);
#undef ENTRY
	return NULL;
}


static bool
is_device_function(const char* name)
{
	static const char* const kDevice[] = {
		"vkDestroyDevice", "vkGetDeviceQueue", "vkGetDeviceQueue2",
		"vkCreateSwapchainKHR", "vkDestroySwapchainKHR", "vkQueuePresentKHR",
		NULL
	};
	for (int i = 0; kDevice[i] != NULL; i++) {
		if (strcmp(name, kDevice[i]) == 0)
			return true;
	}
	return false;
}


EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vos_view_surface_GetDeviceProcAddr(VkDevice device, const char* name)
{
	DeviceData* data = device_data(device);
	if (data == NULL)
		return NULL;
	if (is_device_function(name)) {
		// Only what the driver has: a device without VK_KHR_swapchain
		// keeps reporting none.
		if (data->next(device, name) == NULL)
			return NULL;
		return intercepted(name);
	}
	return data->next(device, name);
}


EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vos_view_surface_GetInstanceProcAddr(VkInstance instance, const char* name)
{
	if (strcmp(name, "vkGetInstanceProcAddr") == 0)
		return (PFN_vkVoidFunction)vos_view_surface_GetInstanceProcAddr;
	if (strcmp(name, "vkGetDeviceProcAddr") == 0)
		return (PFN_vkVoidFunction)vos_view_surface_GetDeviceProcAddr;
	if (strcmp(name, "vkCreateInstance") == 0)
		return (PFN_vkVoidFunction)layer_CreateInstance;
	if (instance == VK_NULL_HANDLE)
		return NULL;
	InstanceData* data = instance_data(instance);
	if (data == NULL)
		return NULL;
	PFN_vkVoidFunction function = intercepted(name);
	if (function == NULL)
		return data->next(instance, name);
	// vkCreateSurfaceRENKU needs the headless surface below it.
	const char* below = strcmp(name, "vkCreateSurfaceRENKU") == 0
		? "vkCreateHeadlessSurfaceEXT" : name;
	if (strcmp(name, "vkCreateDevice") != 0
		&& strcmp(name, "vkDestroyInstance") != 0
		&& data->next(instance, below) == NULL)
		return NULL;
	return function;
}


EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version)
{
	if (version == NULL || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (version->loaderLayerInterfaceVersion > 2)
		version->loaderLayerInterfaceVersion = 2;
	if (version->loaderLayerInterfaceVersion < 2)
		return VK_ERROR_INITIALIZATION_FAILED;
	version->pfnGetInstanceProcAddr = vos_view_surface_GetInstanceProcAddr;
	version->pfnGetDeviceProcAddr = vos_view_surface_GetDeviceProcAddr;
	version->pfnGetPhysicalDeviceProcAddr = NULL;
	return VK_SUCCESS;
}
