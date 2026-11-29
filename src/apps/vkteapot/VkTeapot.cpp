/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// VkTeapot: GLTeapot's teapot, lit and turning, drawn with Vulkan into a
// BView through VK_RENKU_surface (vulkan_renku.h; PORTING.md M11 P6). The model comes
// from the resources GLTeapot uses (teapot_data.rdef).

#include <Application.h>
#include <Resources.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_renku.h>

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <vector>


static const uint32_t kVertexShader[] =
#include "teapot.vert.inc"
;
static const uint32_t kFragmentShader[] =
#include "teapot.frag.inc"
;

static const float kEyeDistance = 3.2f;


// #pragma mark - matrices (column major, Vulkan clip space)


struct Matrix {
	float m[16];

	static Matrix Identity()
	{
		Matrix r = {};
		r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
		return r;
	}

	Matrix operator*(const Matrix& b) const
	{
		Matrix r = {};
		for (int col = 0; col < 4; col++) {
			for (int row = 0; row < 4; row++) {
				float sum = 0;
				for (int k = 0; k < 4; k++)
					sum += m[k * 4 + row] * b.m[col * 4 + k];
				r.m[col * 4 + row] = sum;
			}
		}
		return r;
	}

	// Depth 0..1, y down.
	static Matrix Perspective(float fovY, float aspect, float zNear,
		float zFar)
	{
		float f = 1.0f / tanf(fovY / 2);
		Matrix r = {};
		r.m[0] = f / aspect;
		r.m[5] = -f;
		r.m[10] = zFar / (zNear - zFar);
		r.m[11] = -1;
		r.m[14] = zNear * zFar / (zNear - zFar);
		return r;
	}

	static Matrix Translation(float x, float y, float z)
	{
		Matrix r = Identity();
		r.m[12] = x;
		r.m[13] = y;
		r.m[14] = z;
		return r;
	}

	static Matrix Rotation(float angle, float x, float y, float z)
	{
		float length = sqrtf(x * x + y * y + z * z);
		x /= length;
		y /= length;
		z /= length;
		float c = cosf(angle), s = sinf(angle), t = 1 - c;
		Matrix r = Identity();
		r.m[0] = t * x * x + c;
		r.m[1] = t * x * y + s * z;
		r.m[2] = t * x * z - s * y;
		r.m[4] = t * x * y - s * z;
		r.m[5] = t * y * y + c;
		r.m[6] = t * y * z + s * x;
		r.m[8] = t * x * z + s * y;
		r.m[9] = t * y * z - s * x;
		r.m[10] = t * z * z + c;
		return r;
	}
};


// #pragma mark - the model


struct Vertex {
	float position[3];
	float normal[3];
};


// GLTeapot's model, scaled into the unit cube.
static bool
load_teapot(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices)
{
	BResources* resources = BApplication::AppResources();
	if (resources == NULL)
		return false;
	size_t size = 0;
	const int32* points = (const int32*)resources->LoadResource(B_RAW_TYPE,
		"points", &size);
	if (points == NULL)
		return false;
	size_t count = size / sizeof(int32) / 6;
	float largest = 0;
	for (size_t i = 0; i < count; i++) {
		Vertex v;
		for (int k = 0; k < 3; k++) {
			v.position[k] = 1e-6f * points[i * 6 + k];
			v.normal[k] = 1e-6f * points[i * 6 + 3 + k];
			largest = fmaxf(largest, fabsf(v.position[k]));
		}
		vertices.push_back(v);
	}
	for (Vertex& v : vertices) {
		for (int k = 0; k < 3; k++)
			v.position[k] /= largest;
	}

	const int32* triangles = (const int32*)resources->LoadResource(B_RAW_TYPE,
		"triangles", &size);
	if (triangles == NULL)
		return false;
	for (size_t i = 0; i < size / sizeof(int32); i++) {
		if (triangles[i] < 0 || (size_t)triangles[i] >= count)
			return false;
		indices.push_back((uint32_t)triangles[i]);
	}
	return !indices.empty();
}


// #pragma mark - the renderer


#define CHECK(call) \
	do { \
		VkResult _r = (call); \
		if (_r != VK_SUCCESS) { \
			fprintf(stderr, "VkTeapot: %s: %d\n", #call, (int)_r); \
			return false; \
		} \
	} while (0)


class Renderer {
public:
								Renderer(BView* view);
								~Renderer();

			bool				Init();
			// One frame; false when the loop should stop.
			bool				Frame(float angle);
			float				FramesPerSecond() const { return fFps; }
			const char*			DeviceName() const { return fDeviceName; }

private:
			bool				_CreateSwapchain();
			void				_DestroySwapchain();
			bool				_CreatePipeline();
			bool				_Buffer(VkDeviceSize size,
									VkBufferUsageFlags usage,
									VkMemoryPropertyFlags properties,
									VkBuffer& buffer, VkDeviceMemory& memory);
			int32_t				_MemoryType(uint32_t bits,
									VkMemoryPropertyFlags wanted);

			BView*				fView;
			VkInstance			fInstance;
			VkPhysicalDevice	fPhysicalDevice;
			VkDevice			fDevice;
			uint32_t			fFamily;
			VkQueue				fQueue;
			VkSurfaceKHR		fSurface;
			VkFormat			fFormat;
			VkPresentModeKHR	fPresentMode;

			VkSwapchainKHR		fSwapchain;
			VkExtent2D			fExtent;
			std::vector<VkImage> fImages;
			std::vector<VkImageView> fViews;
			std::vector<VkFramebuffer> fFramebuffers;
			VkImage				fDepth;
			VkDeviceMemory		fDepthMemory;
			VkImageView			fDepthView;

			VkRenderPass		fRenderPass;
			VkPipelineLayout	fLayout;
			VkPipeline			fPipeline;

			VkBuffer			fVertices;
			VkDeviceMemory		fVertexMemory;
			VkBuffer			fIndices;
			VkDeviceMemory		fIndexMemory;
			uint32_t			fIndexCount;

			VkCommandPool		fPool;
			VkCommandBuffer		fCommand;
			VkSemaphore			fAcquired;
			VkSemaphore			fRendered;
			VkFence				fDone;

			bigtime_t			fFpsStart;
			int					fFpsFrames;
			float				fFps;
			char				fDeviceName[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
};


Renderer::Renderer(BView* view)
	:
	fView(view),
	fInstance(VK_NULL_HANDLE),
	fPhysicalDevice(VK_NULL_HANDLE),
	fDevice(VK_NULL_HANDLE),
	fFamily(0),
	fQueue(VK_NULL_HANDLE),
	fSurface(VK_NULL_HANDLE),
	fFormat(VK_FORMAT_B8G8R8A8_UNORM),
	fPresentMode(VK_PRESENT_MODE_FIFO_KHR),
	fSwapchain(VK_NULL_HANDLE),
	fExtent({0, 0}),
	fDepth(VK_NULL_HANDLE),
	fDepthMemory(VK_NULL_HANDLE),
	fDepthView(VK_NULL_HANDLE),
	fRenderPass(VK_NULL_HANDLE),
	fLayout(VK_NULL_HANDLE),
	fPipeline(VK_NULL_HANDLE),
	fVertices(VK_NULL_HANDLE),
	fVertexMemory(VK_NULL_HANDLE),
	fIndices(VK_NULL_HANDLE),
	fIndexMemory(VK_NULL_HANDLE),
	fIndexCount(0),
	fPool(VK_NULL_HANDLE),
	fCommand(VK_NULL_HANDLE),
	fAcquired(VK_NULL_HANDLE),
	fRendered(VK_NULL_HANDLE),
	fDone(VK_NULL_HANDLE),
	fFpsStart(0),
	fFpsFrames(0),
	fFps(0)
{
	fDeviceName[0] = '\0';
}


Renderer::~Renderer()
{
	if (fDevice != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(fDevice);
		_DestroySwapchain();
		vkDestroyPipeline(fDevice, fPipeline, NULL);
		vkDestroyPipelineLayout(fDevice, fLayout, NULL);
		vkDestroyRenderPass(fDevice, fRenderPass, NULL);
		vkDestroyBuffer(fDevice, fVertices, NULL);
		vkFreeMemory(fDevice, fVertexMemory, NULL);
		vkDestroyBuffer(fDevice, fIndices, NULL);
		vkFreeMemory(fDevice, fIndexMemory, NULL);
		vkDestroySemaphore(fDevice, fAcquired, NULL);
		vkDestroySemaphore(fDevice, fRendered, NULL);
		vkDestroyFence(fDevice, fDone, NULL);
		vkDestroyCommandPool(fDevice, fPool, NULL);
		vkDestroyDevice(fDevice, NULL);
	}
	if (fSurface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(fInstance, fSurface, NULL);
	if (fInstance != VK_NULL_HANDLE)
		vkDestroyInstance(fInstance, NULL);
}


bool
Renderer::Init()
{
	std::vector<Vertex> vertices;
	std::vector<uint32_t> indices;
	if (!load_teapot(vertices, indices)) {
		fprintf(stderr, "VkTeapot: the teapot model is missing\n");
		return false;
	}

	const char* instanceExtensions[] = {
		VK_KHR_SURFACE_EXTENSION_NAME, VK_RENKU_SURFACE_EXTENSION_NAME
	};
	VkApplicationInfo app = {};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "VkTeapot";
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo ici = {};
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &app;
	ici.enabledExtensionCount = 2;
	ici.ppEnabledExtensionNames = instanceExtensions;
	CHECK(vkCreateInstance(&ici, NULL, &fInstance));

	VkSurfaceCreateInfoRENKU sci = {};
	sci.sType = VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_RENKU;
	sci.pView = fView;
	CHECK(vkCreateSurfaceRENKU(fInstance, &sci, NULL, &fSurface));

	// The first device with a queue that draws and presents.
	uint32_t count = 0;
	vkEnumeratePhysicalDevices(fInstance, &count, NULL);
	std::vector<VkPhysicalDevice> devices(count);
	vkEnumeratePhysicalDevices(fInstance, &count, devices.data());
	for (VkPhysicalDevice device : devices) {
		uint32_t familyCount = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, NULL);
		std::vector<VkQueueFamilyProperties> families(familyCount);
		vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount,
			families.data());
		for (uint32_t i = 0; i < familyCount; i++) {
			VkBool32 present = VK_FALSE;
			vkGetPhysicalDeviceSurfaceSupportKHR(device, i, fSurface, &present);
			if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0
				&& present) {
				fPhysicalDevice = device;
				fFamily = i;
				break;
			}
		}
		if (fPhysicalDevice != VK_NULL_HANDLE)
			break;
	}
	if (fPhysicalDevice == VK_NULL_HANDLE) {
		fprintf(stderr, "VkTeapot: no Vulkan device can draw into a view\n");
		return false;
	}
	VkPhysicalDeviceProperties properties;
	vkGetPhysicalDeviceProperties(fPhysicalDevice, &properties);
	strlcpy(fDeviceName, properties.deviceName, sizeof(fDeviceName));

	float priority = 1.0f;
	VkDeviceQueueCreateInfo qci = {};
	qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qci.queueFamilyIndex = fFamily;
	qci.queueCount = 1;
	qci.pQueuePriorities = &priority;
	const char* deviceExtensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
	VkDeviceCreateInfo dci = {};
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	dci.enabledExtensionCount = 1;
	dci.ppEnabledExtensionNames = deviceExtensions;
	CHECK(vkCreateDevice(fPhysicalDevice, &dci, NULL, &fDevice));
	vkGetDeviceQueue(fDevice, fFamily, 0, &fQueue);

	uint32_t formatCount = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(fPhysicalDevice, fSurface,
		&formatCount, NULL);
	std::vector<VkSurfaceFormatKHR> formats(formatCount);
	vkGetPhysicalDeviceSurfaceFormatsKHR(fPhysicalDevice, fSurface,
		&formatCount, formats.data());
	// UNORM: GLTeapot's colours are written as they are, without sRGB
	// encoding.
	fFormat = formats.empty() ? VK_FORMAT_B8G8R8A8_UNORM : formats[0].format;
	for (const VkSurfaceFormatKHR& format : formats) {
		if (format.format == VK_FORMAT_B8G8R8A8_UNORM)
			fFormat = format.format;
	}

	// VKTEAPOT_PRESENT_MODE=immediate|mailbox|fifo; FIFO by default.
	fPresentMode = VK_PRESENT_MODE_FIFO_KHR;
	if (const char* mode = getenv("VKTEAPOT_PRESENT_MODE")) {
		VkPresentModeKHR wanted = VK_PRESENT_MODE_FIFO_KHR;
		if (strcmp(mode, "immediate") == 0)
			wanted = VK_PRESENT_MODE_IMMEDIATE_KHR;
		else if (strcmp(mode, "mailbox") == 0)
			wanted = VK_PRESENT_MODE_MAILBOX_KHR;
		uint32_t modeCount = 0;
		vkGetPhysicalDeviceSurfacePresentModesKHR(fPhysicalDevice, fSurface,
			&modeCount, NULL);
		std::vector<VkPresentModeKHR> modes(modeCount);
		vkGetPhysicalDeviceSurfacePresentModesKHR(fPhysicalDevice, fSurface,
			&modeCount, modes.data());
		if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
			fPresentMode = wanted;
		else
			fprintf(stderr, "VkTeapot: present mode %s not offered\n", mode);
	}

	// The model, in host-visible memory: it is written once.
	VkDeviceSize vertexSize = vertices.size() * sizeof(Vertex);
	VkDeviceSize indexSize = indices.size() * sizeof(uint32_t);
	const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
		| VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	if (!_Buffer(vertexSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, host,
			fVertices, fVertexMemory)
		|| !_Buffer(indexSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, host,
			fIndices, fIndexMemory))
		return false;
	void* map;
	CHECK(vkMapMemory(fDevice, fVertexMemory, 0, vertexSize, 0, &map));
	memcpy(map, vertices.data(), vertexSize);
	vkUnmapMemory(fDevice, fVertexMemory);
	CHECK(vkMapMemory(fDevice, fIndexMemory, 0, indexSize, 0, &map));
	memcpy(map, indices.data(), indexSize);
	vkUnmapMemory(fDevice, fIndexMemory);
	fIndexCount = (uint32_t)indices.size();

	VkCommandPoolCreateInfo cpci = {};
	cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = fFamily;
	CHECK(vkCreateCommandPool(fDevice, &cpci, NULL, &fPool));
	VkCommandBufferAllocateInfo cbai = {};
	cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cbai.commandPool = fPool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = 1;
	CHECK(vkAllocateCommandBuffers(fDevice, &cbai, &fCommand));
	VkSemaphoreCreateInfo semci = {};
	semci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	CHECK(vkCreateSemaphore(fDevice, &semci, NULL, &fAcquired));
	CHECK(vkCreateSemaphore(fDevice, &semci, NULL, &fRendered));
	VkFenceCreateInfo fci = {};
	fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
	CHECK(vkCreateFence(fDevice, &fci, NULL, &fDone));

	if (!_CreatePipeline())
		return false;
	return _CreateSwapchain();
}


int32_t
Renderer::_MemoryType(uint32_t bits, VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties props;
	vkGetPhysicalDeviceMemoryProperties(fPhysicalDevice, &props);
	for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
		if ((bits & (1u << i)) != 0
			&& (props.memoryTypes[i].propertyFlags & wanted) == wanted)
			return (int32_t)i;
	}
	return -1;
}


bool
Renderer::_Buffer(VkDeviceSize size, VkBufferUsageFlags usage,
	VkMemoryPropertyFlags properties, VkBuffer& buffer, VkDeviceMemory& memory)
{
	VkBufferCreateInfo bci = {};
	bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bci.size = size;
	bci.usage = usage;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	CHECK(vkCreateBuffer(fDevice, &bci, NULL, &buffer));
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(fDevice, buffer, &req);
	int32_t type = _MemoryType(req.memoryTypeBits, properties);
	if (type < 0)
		return false;
	VkMemoryAllocateInfo mai = {};
	mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = (uint32_t)type;
	CHECK(vkAllocateMemory(fDevice, &mai, NULL, &memory));
	CHECK(vkBindBufferMemory(fDevice, buffer, memory, 0));
	return true;
}


bool
Renderer::_CreatePipeline()
{
	VkAttachmentDescription attachments[2] = {};
	attachments[0].format = fFormat;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	attachments[1].format = VK_FORMAT_D32_SFLOAT;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[1].finalLayout
		= VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	VkAttachmentReference color = {
		0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference depth = {
		1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass = {};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color;
	subpass.pDepthStencilAttachment = &depth;
	VkSubpassDependency dependency = {};
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
		| VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
		| VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
		| VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	VkRenderPassCreateInfo rpci = {};
	rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	rpci.attachmentCount = 2;
	rpci.pAttachments = attachments;
	rpci.subpassCount = 1;
	rpci.pSubpasses = &subpass;
	rpci.dependencyCount = 1;
	rpci.pDependencies = &dependency;
	CHECK(vkCreateRenderPass(fDevice, &rpci, NULL, &fRenderPass));

	VkShaderModule modules[2];
	VkShaderModuleCreateInfo smci = {};
	smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smci.codeSize = sizeof(kVertexShader);
	smci.pCode = kVertexShader;
	CHECK(vkCreateShaderModule(fDevice, &smci, NULL, &modules[0]));
	smci.codeSize = sizeof(kFragmentShader);
	smci.pCode = kFragmentShader;
	CHECK(vkCreateShaderModule(fDevice, &smci, NULL, &modules[1]));
	VkPipelineShaderStageCreateInfo stages[2] = {};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = modules[0];
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = modules[1];
	stages[1].pName = "main";

	VkVertexInputBindingDescription binding = {
		0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX };
	VkVertexInputAttributeDescription attributes[2] = {
		{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position) },
		{ 1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal) },
	};
	VkPipelineVertexInputStateCreateInfo input = {};
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 2;
	input.pVertexAttributeDescriptions = attributes;
	VkPipelineInputAssemblyStateCreateInfo assembly = {};
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport = {};
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster = {};
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	// The model's triangles wind either way, as in GLTeapot.
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample = {};
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depthState = {};
	depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depthState.depthTestEnable = VK_TRUE;
	depthState.depthWriteEnable = VK_TRUE;
	depthState.depthCompareOp = VK_COMPARE_OP_LESS;
	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT
		| VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
		| VK_COLOR_COMPONENT_A_BIT;
	VkPipelineColorBlendStateCreateInfo blend = {};
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1;
	blend.pAttachments = &blendAttachment;
	VkDynamicState dynamics[] = {
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic = {};
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamics;

	VkPushConstantRange push = {
		VK_SHADER_STAGE_VERTEX_BIT, 0, 2 * sizeof(Matrix) };
	VkPipelineLayoutCreateInfo plci = {};
	plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	plci.pushConstantRangeCount = 1;
	plci.pPushConstantRanges = &push;
	CHECK(vkCreatePipelineLayout(fDevice, &plci, NULL, &fLayout));

	VkGraphicsPipelineCreateInfo gpci = {};
	gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	gpci.stageCount = 2;
	gpci.pStages = stages;
	gpci.pVertexInputState = &input;
	gpci.pInputAssemblyState = &assembly;
	gpci.pViewportState = &viewport;
	gpci.pRasterizationState = &raster;
	gpci.pMultisampleState = &multisample;
	gpci.pDepthStencilState = &depthState;
	gpci.pColorBlendState = &blend;
	gpci.pDynamicState = &dynamic;
	gpci.layout = fLayout;
	gpci.renderPass = fRenderPass;
	VkResult result = vkCreateGraphicsPipelines(fDevice, VK_NULL_HANDLE, 1,
		&gpci, NULL, &fPipeline);
	vkDestroyShaderModule(fDevice, modules[0], NULL);
	vkDestroyShaderModule(fDevice, modules[1], NULL);
	CHECK(result);
	return true;
}


bool
Renderer::_CreateSwapchain()
{
	VkSurfaceCapabilitiesKHR caps;
	CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(fPhysicalDevice, fSurface,
		&caps));
	fExtent = caps.currentExtent;
	// The view's window was too busy to say: ask it ourselves.
	if (fExtent.width == UINT32_MAX) {
		fExtent = { 640, 480 };
		if (fView->LockLooperWithTimeout(500000) == B_OK) {
			BRect bounds = fView->Bounds();
			fView->UnlockLooper();
			fExtent = { (uint32_t)bounds.IntegerWidth() + 1,
				(uint32_t)bounds.IntegerHeight() + 1 };
		}
	}
	fExtent.width = std::max(fExtent.width, caps.minImageExtent.width);
	fExtent.height = std::max(fExtent.height, caps.minImageExtent.height);
	VkSwapchainCreateInfoKHR sci = {};
	sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	sci.surface = fSurface;
	sci.minImageCount = std::max(2u, caps.minImageCount);
	sci.imageFormat = fFormat;
	sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	sci.imageExtent = fExtent;
	sci.imageArrayLayers = 1;
	sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	sci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	sci.presentMode = fPresentMode;
	sci.clipped = VK_TRUE;
	sci.oldSwapchain = fSwapchain;
	VkSwapchainKHR swapchain;
	CHECK(vkCreateSwapchainKHR(fDevice, &sci, NULL, &swapchain));
	_DestroySwapchain();
	fSwapchain = swapchain;

	uint32_t count = 0;
	vkGetSwapchainImagesKHR(fDevice, fSwapchain, &count, NULL);
	fImages.resize(count);
	vkGetSwapchainImagesKHR(fDevice, fSwapchain, &count, fImages.data());

	VkImageCreateInfo ici = {};
	ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = VK_FORMAT_D32_SFLOAT;
	ici.extent = { fExtent.width, fExtent.height, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	CHECK(vkCreateImage(fDevice, &ici, NULL, &fDepth));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(fDevice, fDepth, &req);
	int32_t type = _MemoryType(req.memoryTypeBits,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (type < 0)
		type = _MemoryType(req.memoryTypeBits, 0);
	VkMemoryAllocateInfo mai = {};
	mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = (uint32_t)type;
	CHECK(vkAllocateMemory(fDevice, &mai, NULL, &fDepthMemory));
	CHECK(vkBindImageMemory(fDevice, fDepth, fDepthMemory, 0));

	VkImageViewCreateInfo ivci = {};
	ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	ivci.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
	ivci.image = fDepth;
	ivci.format = VK_FORMAT_D32_SFLOAT;
	CHECK(vkCreateImageView(fDevice, &ivci, NULL, &fDepthView));

	ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	ivci.format = fFormat;
	for (VkImage image : fImages) {
		ivci.image = image;
		VkImageView view;
		CHECK(vkCreateImageView(fDevice, &ivci, NULL, &view));
		fViews.push_back(view);
		VkImageView attachments[2] = { view, fDepthView };
		VkFramebufferCreateInfo fbci = {};
		fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		fbci.renderPass = fRenderPass;
		fbci.attachmentCount = 2;
		fbci.pAttachments = attachments;
		fbci.width = fExtent.width;
		fbci.height = fExtent.height;
		fbci.layers = 1;
		VkFramebuffer framebuffer;
		CHECK(vkCreateFramebuffer(fDevice, &fbci, NULL, &framebuffer));
		fFramebuffers.push_back(framebuffer);
	}
	return true;
}


void
Renderer::_DestroySwapchain()
{
	for (VkFramebuffer framebuffer : fFramebuffers)
		vkDestroyFramebuffer(fDevice, framebuffer, NULL);
	for (VkImageView view : fViews)
		vkDestroyImageView(fDevice, view, NULL);
	fFramebuffers.clear();
	fViews.clear();
	fImages.clear();
	if (fDepthView != VK_NULL_HANDLE)
		vkDestroyImageView(fDevice, fDepthView, NULL);
	if (fDepth != VK_NULL_HANDLE)
		vkDestroyImage(fDevice, fDepth, NULL);
	if (fDepthMemory != VK_NULL_HANDLE)
		vkFreeMemory(fDevice, fDepthMemory, NULL);
	fDepthView = VK_NULL_HANDLE;
	fDepth = VK_NULL_HANDLE;
	fDepthMemory = VK_NULL_HANDLE;
	if (fSwapchain != VK_NULL_HANDLE)
		vkDestroySwapchainKHR(fDevice, fSwapchain, NULL);
	fSwapchain = VK_NULL_HANDLE;
}


bool
Renderer::Frame(float angle)
{
	CHECK(vkWaitForFences(fDevice, 1, &fDone, VK_TRUE, UINT64_MAX));

	uint32_t index = 0;
	VkResult result = vkAcquireNextImageKHR(fDevice, fSwapchain, UINT64_MAX,
		fAcquired, VK_NULL_HANDLE, &index);
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		vkDeviceWaitIdle(fDevice);
		return _CreateSwapchain();
	}
	if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
		fprintf(stderr, "VkTeapot: acquire: %d\n", (int)result);
		return false;
	}
	CHECK(vkResetFences(fDevice, 1, &fDone));

	float aspect = (float)fExtent.width / (float)std::max(1u, fExtent.height);
	Matrix model = Matrix::Rotation(angle, 0.3f, 1.0f, 0.15f)
		* Matrix::Rotation(-0.35f, 1, 0, 0);
	Matrix transform[2];
	transform[0] = Matrix::Perspective(0.8f, aspect, 0.1f, 20.0f)
		* Matrix::Translation(0, 0, -kEyeDistance) * model;
	transform[1] = model;

	vkResetCommandBuffer(fCommand, 0);
	VkCommandBufferBeginInfo begin = {};
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	CHECK(vkBeginCommandBuffer(fCommand, &begin));
	VkClearValue clears[2];
	// GLTeapot's background (bgColor, black).
	clears[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
	clears[1].depthStencil = { 1.0f, 0 };
	VkRenderPassBeginInfo rpbi = {};
	rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	rpbi.renderPass = fRenderPass;
	rpbi.framebuffer = fFramebuffers[index];
	rpbi.renderArea = { { 0, 0 }, fExtent };
	rpbi.clearValueCount = 2;
	rpbi.pClearValues = clears;
	vkCmdBeginRenderPass(fCommand, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(fCommand, VK_PIPELINE_BIND_POINT_GRAPHICS, fPipeline);
	VkViewport viewport = { 0, 0, (float)fExtent.width,
		(float)fExtent.height, 0, 1 };
	VkRect2D scissor = { { 0, 0 }, fExtent };
	vkCmdSetViewport(fCommand, 0, 1, &viewport);
	vkCmdSetScissor(fCommand, 0, 1, &scissor);
	vkCmdPushConstants(fCommand, fLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
		sizeof(transform), transform);
	VkDeviceSize offset = 0;
	vkCmdBindVertexBuffers(fCommand, 0, 1, &fVertices, &offset);
	vkCmdBindIndexBuffer(fCommand, fIndices, 0, VK_INDEX_TYPE_UINT32);
	vkCmdDrawIndexed(fCommand, fIndexCount, 1, 0, 0, 0);
	vkCmdEndRenderPass(fCommand);
	CHECK(vkEndCommandBuffer(fCommand));

	VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	VkSubmitInfo submit = {};
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1;
	submit.pWaitSemaphores = &fAcquired;
	submit.pWaitDstStageMask = &wait;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &fCommand;
	submit.signalSemaphoreCount = 1;
	submit.pSignalSemaphores = &fRendered;
	CHECK(vkQueueSubmit(fQueue, 1, &submit, fDone));

	VkPresentInfoKHR present = {};
	present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = 1;
	present.pWaitSemaphores = &fRendered;
	present.swapchainCount = 1;
	present.pSwapchains = &fSwapchain;
	present.pImageIndices = &index;
	result = vkQueuePresentKHR(fQueue, &present);
	if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) {
		vkDeviceWaitIdle(fDevice);
		if (!_CreateSwapchain())
			return false;
	} else if (result != VK_SUCCESS) {
		fprintf(stderr, "VkTeapot: present: %d\n", (int)result);
		return false;
	}

	bigtime_t now = system_time();
	if (fFpsStart == 0)
		fFpsStart = now;
	fFpsFrames++;
	if (now - fFpsStart >= 1000000) {
		fFps = fFpsFrames * 1e6f / (float)(now - fFpsStart);
		fFpsStart = now;
		fFpsFrames = 0;
	}
	return true;
}


// #pragma mark - the window


class TeapotWindow : public BWindow {
public:
	TeapotWindow()
		:
		BWindow(BRect(100, 100, 100 + 640 - 1, 100 + 480 - 1), "VkTeapot",
			B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE),
		fThread(-1),
		fQuit(false)
	{
		fView = new BView(Bounds(), "vulkan", B_FOLLOW_ALL, 0);
		AddChild(fView);
		SetSizeLimits(64, 8192, 64, 8192);
	}

	void Start()
	{
		fThread = spawn_thread(_RenderEntry, "VkTeapot render",
			B_DISPLAY_PRIORITY, this);
		resume_thread(fThread);
	}

	virtual bool QuitRequested()
	{
		// The renderer locks this window to present: let it go while it
		// stops.
		fQuit = true;
		if (fThread >= 0) {
			UnlockLooper();
			status_t result;
			wait_for_thread(fThread, &result);
			LockLooper();
			fThread = -1;
		}
		return true;
	}

private:
	static status_t _RenderEntry(void* data)
	{
		((TeapotWindow*)data)->_Render();
		return B_OK;
	}

	void _Render()
	{
		Renderer renderer(fView);
		if (!renderer.Init()) {
			if (!fQuit)
				PostMessage(B_QUIT_REQUESTED);
			return;
		}
		bigtime_t start = system_time();
		bigtime_t titled = 0;
		while (!fQuit) {
			float angle = (system_time() - start) / 1e6f * 0.8f;
			if (!renderer.Frame(angle)) {
				if (!fQuit)
					PostMessage(B_QUIT_REQUESTED);
				break;
			}
			bigtime_t now = system_time();
			if (now - titled > 1000000 && renderer.FramesPerSecond() > 0) {
				BString title;
				title.SetToFormat("VkTeapot: %.1f fps (%s)",
					renderer.FramesPerSecond(), renderer.DeviceName());
				if (LockLooperWithTimeout(100000) == B_OK) {
					SetTitle(title.String());
					UnlockLooper();
				}
				titled = now;
			}
		}
	}

	BView*				fView;
	thread_id			fThread;
	std::atomic<bool>	fQuit;
};


class TeapotApp : public BApplication {
public:
	TeapotApp()
		:
		BApplication("application/x-vnd.vos-VkTeapot")
	{
	}

	virtual void ReadyToRun()
	{
		TeapotWindow* window = new TeapotWindow();
		window->Show();
		window->Start();
	}
};


int
main()
{
	TeapotApp app;
	app.Run();
	return 0;
}
