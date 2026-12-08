#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "include/vulkan/vulkan.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "../../console.h"
#include "../../i_system.h"
#include "../../i_time.h"
#include "../../screen.h"
#include "../../sdl/sdlmain.h"
#include "../hw_drv.h"
#include "../hw_main.h"
#include "vk_driver.h"
#include "ship_spirv.h"
#include "wipe_spirv.h"
#include "lighting_spirv.h"

#define INSTANCE_FUNCTIONS(X) \
	X(DestroyInstance) X(DestroySurfaceKHR) X(EnumeratePhysicalDevices) \
	X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties) \
	X(GetPhysicalDeviceFeatures2) X(GetPhysicalDeviceFormatProperties) \
	X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceSurfaceSupportKHR) \
	X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
	X(GetPhysicalDeviceSurfacePresentModesKHR) X(CreateDevice) X(GetDeviceProcAddr)

#define DEVICE_FUNCTIONS(X) \
	X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) X(QueuePresentKHR) \
	X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) \
	X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(FreeCommandBuffers) \
	X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) \
	X(CreateSemaphore) X(DestroySemaphore) X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) \
	X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
	X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
	X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
	X(CreateSampler) X(DestroySampler) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
	X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(FreeDescriptorSets) X(UpdateDescriptorSets) \
	X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
	X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreatePipelineCache) X(DestroyPipelineCache) \
	X(CmdPipelineBarrier) X(CmdBeginRendering) X(CmdEndRendering) X(CmdClearAttachments) X(CmdClearColorImage) \
	X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdCopyImage) X(CmdBlitImage) \
	X(CmdSetViewport) X(CmdSetScissor) X(CmdBindPipeline) X(CmdBindDescriptorSets) \
	X(CmdSetStencilTestEnable) X(CmdSetStencilOp) X(CmdSetStencilReference) X(CmdSetStencilWriteMask) \
	X(CmdPushConstants) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdDraw) X(CmdDrawIndexed)

#define DECLARE_VK(name) static PFN_vk##name qvk##name;
INSTANCE_FUNCTIONS(DECLARE_VK)
DEVICE_FUNCTIONS(DECLARE_VK)

enum { FRAME_COUNT = 2, MAX_TEXTURES = 8192, SCREEN_TEXTURES = 5, MAX_PIPELINES = 384 };
#define UPLOAD_PAGE_BYTES (16u * 1024u * 1024u)
#define UPLOAD_PAGE_IDLE_FRAMES 60
#define DRAW_STAGES (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)

enum {
	SAMPLER_REPEAT_X = 1,
	SAMPLER_REPEAT_Y = 2,
	SAMPLER_LINEAR_MAG = 4,
	SAMPLER_LINEAR_MIN = 8,
	SAMPLER_MIPMAP = 16,
	SAMPLER_FILTER_COUNT = 32,
	SAMPLER_ANISOTROPY_LEVELS = 5,
	SAMPLER_COUNT = SAMPLER_FILTER_COUNT * SAMPLER_ANISOTROPY_LEVELS,
	TEXTURE_MAX_MIP_LEVELS = 6,
};

typedef struct {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkImageLayout layout;
	VkImageAspectFlags aspect;
	VkDescriptorSet descriptor;
	VkDeviceSize allocation_size;
	UINT32 width, height, mip_levels;
	boolean mips_ready;
} vk_image_t;

static vk_image_t palette_lookup, screen_palette;

typedef struct {
	VkBuffer buffer;
	VkDeviceMemory memory;
	unsigned char *map;
} vk_buffer_t;

typedef struct vk_upload_page {
	vk_buffer_t buffer;
	VkDeviceSize capacity, used;
	unsigned idle_frames;
	struct vk_upload_page *next;
} vk_upload_page_t;

typedef struct {
	VkBuffer buffer;
	VkDeviceSize offset;
} vk_upload_slice_t;

typedef struct {
	VkCommandBuffer command;
	VkSemaphore acquired;
	VkFence done;
	UINT64 serial;
	vk_upload_page_t *uploads, *upload_page;
	vk_image_t color, depth;
} vk_frame_t;

typedef struct {
	VkImage image;
	VkSemaphore complete;
} vk_swap_image_t;

typedef struct {
	vk_image_t image;
	GLMipmap_t *owner;
	boolean light_table;
	UINT32 software_preload_generation;
	UINT64 retire_serial;
	unsigned flags;
} vk_texture_t;

typedef struct {
	float matrix[16];
	UINT32 rgba;
	float cutoff;
	UINT32 wipe_mode;
	UINT32 tint, fade, light, effect;
	float time;
} vk_draw_t;

typedef enum {
	VK_LIGHT_NONE, VK_LIGHT_FLOOR, VK_LIGHT_WALL, VK_LIGHT_WATER, VK_LIGHT_FOG,
	VK_LIGHT_PALETTE, VK_LIGHT_COLORMAP
} vk_light_t;
static vk_light_t shader_effect;
static boolean shaders_enabled;
static float shader_time;

typedef enum {
	VK_DRAW_NORMAL, VK_DRAW_SKY, VK_DRAW_WIPE, VK_DRAW_MODEL, VK_DRAW_MODEL_REVERSED
} vk_draw_kind_t;
static boolean model_lighting, view_reversed;
enum { VK_WIPE_BLEND, VK_WIPE_DARKEN, VK_WIPE_BRIGHTEN };

typedef struct {
	unsigned key;
	VkPipeline pipeline;
} vk_pipeline_t;


static HWND surface_window;
static SDL_Window *surface_owner;
static boolean vulkan_library_loaded;
static VkInstance instance;
static VkSurfaceKHR surface;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static UINT32 queue_family;
static VkCommandPool command_pool;
static VkSwapchainKHR swapchain;
static vk_swap_image_t *swap_images;
static UINT32 swap_count;
static VkExtent2D swap_extent, extent;
static VkFormat color_format, depth_format, compact_texture_format;
static boolean linear_present_supported;
static VkImageAspectFlags depth_aspect;
static VkCompareOp portal_compare;
static VkStencilOp portal_pass;
static UINT32 portal_reference;
static boolean portal_enabled, portal_dirty;
static VkPresentModeKHR present_mode;
static boolean swap_invalid, active_frame, rendering, frame_has_color;
static vk_frame_t frames[FRAME_COUNT], *frame, *last_frame;
static unsigned frame_index;
static UINT64 serial, completed_serial;

static VkDescriptorSetLayout image_layout, sampler_layout;
static VkDescriptorPool descriptor_pool;
static VkDescriptorSet samplers[SAMPLER_COUNT];
static VkSampler sampler_handles[SAMPLER_COUNT];
static boolean texture_mipmaps;
static float max_anisotropy;
static VkPipelineLayout pipeline_layout;
static VkPipelineCache pipeline_cache;
static VkShaderModule vertex_shader, sky_shader, fragment_shader, wipe_shader, lighting_shader, palette_shader;
static vk_pipeline_t pipelines[MAX_PIPELINES];
static unsigned pipeline_count;
static vk_pipeline_t *last_pipeline;
static VkPipeline bound_pipeline;
static VkDescriptorSet bound_image, bound_sampler, bound_lookup, bound_palette;
static vk_upload_slice_t bound_vertices, bound_indices;
static VkIndexType bound_index_type;

static vk_texture_t textures[MAX_TEXTURES];
static unsigned first_free = 1, texture_count = 1, current_texture;
static unsigned retired_texture_count;
static UINT32 software_preload_generation;
static vk_image_t white, screen_images[SCREEN_TEXTURES];
static RGBA_t texture_palette[256];
static RGBA_t *texture_decode_buffer;
static size_t texture_decode_capacity;
static int texture_filter, sprite_filter;
static boolean color_write = true;
static VkClearColorValue clear_color;
static VkViewport viewport;
static float near_plane = NZCLIP_PLANE;
static float model[16], projection[16];
static boolean split_view;
static vk_draw_t draw_parameters;
static boolean matrix_dirty, draw_dirty;
static const FOutVector *batch_vertices;
static vk_upload_slice_t batch_upload;

static void VK_Check(VkResult result, const char *operation)
{
	if (result != VK_SUCCESS)
	{
		CON_StopRefresh();
		I_Error("Native Vulkan: %s failed (%d). Launch with -opengl to use OpenGL.",
			operation, (int)result);
	}
}

#define CHECK(command) VK_Check(qvk##command, #command)

static UINT32 FindMemoryType(UINT32 bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags avoid)
{
	for (unsigned pass = 0; pass < 2; ++pass)
		for (UINT32 i = 0; i < memory_properties.memoryTypeCount; ++i)
		{
			const VkMemoryPropertyFlags flags = memory_properties.memoryTypes[i].propertyFlags;
			if ((bits & (1u << i)) && (flags & required) == required && (pass || !(flags & avoid)))
				return i;
		}
	return UINT32_MAX;
}

static VkResult TryAllocateMemory(VkMemoryRequirements requirements, VkMemoryPropertyFlags flags,
	VkMemoryPropertyFlags preferred, VkDeviceMemory *memory)
{
	const VkMemoryPropertyFlags avoid = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
		? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0;
	UINT32 type = FindMemoryType(requirements.memoryTypeBits, flags | preferred, avoid);
	if (type == UINT32_MAX && preferred)
		type = FindMemoryType(requirements.memoryTypeBits, flags, avoid);
	if (type == UINT32_MAX)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	const VkMemoryAllocateInfo info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = requirements.size,
		.memoryTypeIndex = type,
	};
	const VkResult result = qvkAllocateMemory(device, &info, NULL, memory);
	if (result != VK_SUCCESS)
		*memory = VK_NULL_HANDLE;
	return result;
}

static void DestroyBuffer(vk_buffer_t *buffer)
{
	if (buffer->map)
		qvkUnmapMemory(device, buffer->memory);
	if (buffer->buffer)
		qvkDestroyBuffer(device, buffer->buffer, NULL);
	if (buffer->memory)
		qvkFreeMemory(device, buffer->memory, NULL);
	memset(buffer, 0, sizeof *buffer);
}

static VkResult TryCreateBuffer(vk_buffer_t *buffer, VkDeviceSize size, VkBufferUsageFlags usage)
{
	const VkBufferCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	vk_buffer_t staged = {0};
	VkMemoryRequirements requirements;
	void *map;
	VkResult result = qvkCreateBuffer(device, &info, NULL, &staged.buffer);
	if (result != VK_SUCCESS)
		return result;
	qvkGetBufferMemoryRequirements(device, staged.buffer, &requirements);
	result = TryAllocateMemory(requirements,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		(usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0, &staged.memory);
	if (result != VK_SUCCESS
	|| (result = qvkBindBufferMemory(device, staged.buffer, staged.memory, 0)) != VK_SUCCESS
	|| (result = qvkMapMemory(device, staged.memory, 0, VK_WHOLE_SIZE, 0, &map)) != VK_SUCCESS)
	{
		DestroyBuffer(&staged);
		return result;
	}
	staged.map = map;
	*buffer = staged;
	return VK_SUCCESS;
}

static void CreateBuffer(vk_buffer_t *buffer, VkDeviceSize size, VkBufferUsageFlags usage)
{
	VK_Check(TryCreateBuffer(buffer, size, usage), "Creating a buffer");
}

static VkResult TryCreateUploadPage(VkDeviceSize capacity, vk_upload_page_t **output)
{
	vk_upload_page_t *page = calloc(1, sizeof *page);
	if (!page)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	const VkResult result = TryCreateBuffer(&page->buffer, capacity,
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
	if (result != VK_SUCCESS)
	{
		free(page);
		return result;
	}
	page->capacity = capacity;
	*output = page;
	return VK_SUCCESS;
}

static vk_upload_page_t *CreateUploadPage(VkDeviceSize capacity)
{
	vk_upload_page_t *page = NULL;
	VK_Check(TryCreateUploadPage(capacity, &page), "Creating an upload page");
	return page;
}

static void DestroyUploadPage(vk_upload_page_t *page)
{
	DestroyBuffer(&page->buffer);
	free(page);
}

static VkResult TryAllocateSet(VkDescriptorSetLayout layout, VkDescriptorSet *descriptor)
{
	const VkDescriptorSetAllocateInfo info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &layout,
	};
	const VkResult result = qvkAllocateDescriptorSets(device, &info, descriptor);
	if (result != VK_SUCCESS)
		*descriptor = VK_NULL_HANDLE;
	return result;
}

static VkDescriptorSet AllocateSet(VkDescriptorSetLayout layout)
{
	VkDescriptorSet descriptor = VK_NULL_HANDLE;
	VK_Check(TryAllocateSet(layout, &descriptor), "Allocating a descriptor set");
	return descriptor;
}

static void DestroyImage(vk_image_t *image);

static VkResult TryCreateImage(vk_image_t *image, UINT32 width, UINT32 height, UINT32 mip_levels, VkFormat format,
	VkImageAspectFlags aspect, VkImageUsageFlags usage)
{
	const VkImageCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
		.format = format, .extent = {width, height, 1}, .mipLevels = mip_levels, .arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VkMemoryRequirements requirements;
	VkImageViewCreateInfo view = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = format, .subresourceRange = {aspect, 0, mip_levels, 0, 1},
	};
	VkImage handle;
	VkResult result = qvkCreateImage(device, &info, NULL, &handle);
	if (result != VK_SUCCESS)
		return result;
	image->image = handle;
	qvkGetImageMemoryRequirements(device, handle, &requirements);
	view.image = handle;
	VkImageView handle_view;
	if ((result = TryAllocateMemory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &image->memory)) != VK_SUCCESS
	|| (result = qvkBindImageMemory(device, handle, image->memory, 0)) != VK_SUCCESS
	|| (result = qvkCreateImageView(device, &view, NULL, &handle_view)) != VK_SUCCESS)
	{
		DestroyImage(image);
		return result;
	}
	image->view = handle_view;
	image->aspect = aspect;
	image->layout = VK_IMAGE_LAYOUT_UNDEFINED;
	image->allocation_size = requirements.size;
	image->width = width;
	image->height = height;
	image->mip_levels = mip_levels;
	if (usage & VK_IMAGE_USAGE_SAMPLED_BIT)
	{
		const VkDescriptorImageInfo sampled = {.imageView = image->view,
			.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		result = TryAllocateSet(image_layout, &image->descriptor);
		if (result != VK_SUCCESS)
		{
			DestroyImage(image);
			return result;
		}
		const VkWriteDescriptorSet write = {
			.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = image->descriptor,
			.descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &sampled,
		};
		qvkUpdateDescriptorSets(device, 1, &write, 0, NULL);
	}
	return VK_SUCCESS;
}

static void CreateImage(vk_image_t *image, UINT32 width, UINT32 height, UINT32 mip_levels, VkFormat format,
	VkImageAspectFlags aspect, VkImageUsageFlags usage)
{
	VK_Check(TryCreateImage(image, width, height, mip_levels, format, aspect, usage), "Creating an image");
}

static void DestroyImage(vk_image_t *image)
{
	if (!image->image)
		return;
	if (image->descriptor)
		qvkFreeDescriptorSets(device, descriptor_pool, 1, &image->descriptor);
	qvkDestroyImageView(device, image->view, NULL);
	qvkDestroyImage(device, image->image, NULL);
	qvkFreeMemory(device, image->memory, NULL);
	memset(image, 0, sizeof *image);
}

static VkResult TryCreateShader(const UINT32 *code, size_t size, VkShaderModule *module)
{
	const VkShaderModuleCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code,
	};
	const VkResult result = qvkCreateShaderModule(device, &info, NULL, module);
	if (result != VK_SUCCESS)
		*module = VK_NULL_HANDLE;
	return result;
}

static VkResult TryCreateDescriptorLayout(VkDescriptorType type, VkDescriptorSetLayout *layout)
{
	const VkDescriptorSetLayoutBinding binding = {
		.binding = 0, .descriptorCount = 1, .descriptorType = type, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
	};
	const VkDescriptorSetLayoutCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding,
	};
	const VkResult result = qvkCreateDescriptorSetLayout(device, &info, NULL, layout);
	if (result != VK_SUCCESS)
		*layout = VK_NULL_HANDLE;
	return result;
}

static VkResult TryCreateSemaphore(VkSemaphore *semaphore)
{
	const VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	const VkResult result = qvkCreateSemaphore(device, &info, NULL, semaphore);
	if (result != VK_SUCCESS)
		*semaphore = VK_NULL_HANDLE;
	return result;
}

static VkSemaphore Semaphore(void)
{
	VkSemaphore semaphore = VK_NULL_HANDLE;
	VK_Check(TryCreateSemaphore(&semaphore), "Creating a semaphore");
	return semaphore;
}

static VkResult TryAllocateCommandBuffer(VkCommandBuffer *command)
{
	const VkCommandBufferAllocateInfo info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
	};
	const VkResult result = qvkAllocateCommandBuffers(device, &info, command);
	if (result != VK_SUCCESS)
		*command = VK_NULL_HANDLE;
	return result;
}

static VkCommandBuffer CommandBuffer(void)
{
	VkCommandBuffer command = VK_NULL_HANDLE;
	VK_Check(TryAllocateCommandBuffer(&command), "Allocating a command buffer");
	return command;
}

static VkDescriptorSet GetSampler(unsigned index)
{
	if (samplers[index])
		return samplers[index];

	const unsigned anisotropy = index / SAMPLER_FILTER_COUNT;
	const VkSamplerCreateInfo filter = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = (index & SAMPLER_LINEAR_MAG) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
		.minFilter = (index & SAMPLER_LINEAR_MIN) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
		.mipmapMode = (index & SAMPLER_MIPMAP) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = (index & SAMPLER_REPEAT_X) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV = (index & SAMPLER_REPEAT_Y) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.anisotropyEnable = anisotropy != 0,
		.maxAnisotropy = anisotropy ? min((float)(1u << anisotropy), max_anisotropy) : 1.0f,
		.maxLod = (index & SAMPLER_MIPMAP) ? (float)(TEXTURE_MAX_MIP_LEVELS - 1) : 0.25f,
	};
	CHECK(CreateSampler(device, &filter, NULL, &sampler_handles[index]));
	samplers[index] = AllocateSet(sampler_layout);
	const VkDescriptorImageInfo sampler = {.sampler = sampler_handles[index]};
	const VkWriteDescriptorSet write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = samplers[index],
		.descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &sampler,
	};
	qvkUpdateDescriptorSets(device, 1, &write, 0, NULL);
	if (getenv("SRB2_VK_TEXTURE_PROFILE"))
		I_OutputMsg("VKTEXPROFILE sampler mipmaps=%d mag=%d min=%d anisotropy=%.1f\n",
			(index & SAMPLER_MIPMAP) != 0, (int)filter.magFilter, (int)filter.minFilter, filter.maxAnisotropy);
	return samplers[index];
}

static VkResult CreateDrawingResources(void)
{
	VkResult result;
	if ((result = TryCreateDescriptorLayout(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &image_layout)) != VK_SUCCESS
	|| (result = TryCreateDescriptorLayout(VK_DESCRIPTOR_TYPE_SAMPLER, &sampler_layout)) != VK_SUCCESS)
		return result;

	const VkDescriptorPoolSize sizes[] = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES + SCREEN_TEXTURES + 1u},
		{VK_DESCRIPTOR_TYPE_SAMPLER, SAMPLER_COUNT},
	};
	const VkDescriptorPoolCreateInfo descriptors = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
		.maxSets = sizes[0].descriptorCount + sizes[1].descriptorCount, .poolSizeCount = 2, .pPoolSizes = sizes,
	};
	VkDescriptorPool pool;
	result = qvkCreateDescriptorPool(device, &descriptors, NULL, &pool);
	if (result != VK_SUCCESS)
		return result;
	descriptor_pool = pool;

	const VkDescriptorSetLayout layouts[] = {image_layout, sampler_layout, image_layout, image_layout};
	const VkPushConstantRange constants = {.stageFlags = DRAW_STAGES, .size = sizeof(vk_draw_t)};
	const VkPipelineLayoutCreateInfo layout = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = sizeof layouts / sizeof layouts[0], .pSetLayouts = layouts,
		.pushConstantRangeCount = 1, .pPushConstantRanges = &constants,
	};
	const VkPipelineCacheCreateInfo cache = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
	VkPipelineLayout layout_handle;
	result = qvkCreatePipelineLayout(device, &layout, NULL, &layout_handle);
	if (result != VK_SUCCESS)
		return result;
	pipeline_layout = layout_handle;

	VkPipelineCache cache_handle;
	result = qvkCreatePipelineCache(device, &cache, NULL, &cache_handle);
	if (result != VK_SUCCESS)
		return result;
	pipeline_cache = cache_handle;

	if ((result = TryCreateShader(ship_vertex, sizeof ship_vertex, &vertex_shader)) != VK_SUCCESS
	|| (result = TryCreateShader(ship_sky, sizeof ship_sky, &sky_shader)) != VK_SUCCESS
	|| (result = TryCreateShader(ship_fragment, sizeof ship_fragment, &fragment_shader)) != VK_SUCCESS
	|| (result = TryCreateShader(wipe_fragment, sizeof wipe_fragment, &wipe_shader)) != VK_SUCCESS
	|| (result = TryCreateShader(lighting_fragment, sizeof lighting_fragment, &lighting_shader)) != VK_SUCCESS
	|| (result = TryCreateShader(palette_fragment, sizeof palette_fragment, &palette_shader)) != VK_SUCCESS)
		return result;

	const VkCommandPoolCreateInfo commands = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = queue_family,
	};
	VkCommandPool pool_handle;
	result = qvkCreateCommandPool(device, &commands, NULL, &pool_handle);
	if (result != VK_SUCCESS)
		return result;
	command_pool = pool_handle;

	const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	for (unsigned i = 0; i < FRAME_COUNT; ++i)
	{
		VkFence done;
		if ((result = TryAllocateCommandBuffer(&frames[i].command)) != VK_SUCCESS
		|| (result = TryCreateSemaphore(&frames[i].acquired)) != VK_SUCCESS
		|| (result = qvkCreateFence(device, &fence, NULL, &done)) != VK_SUCCESS)
			return result;
		frames[i].done = done;
		result = TryCreateUploadPage(UPLOAD_PAGE_BYTES, &frames[i].uploads);
		if (result != VK_SUCCESS)
			return result;
	}
	return VK_SUCCESS;
}

static boolean AllowStart(VkResult result, const char *operation)
{
	if (result == VK_SUCCESS)
		return true;
	SDL_SetError("%s failed (Vulkan error %d)", operation, (int)result);
	return false;
}

static boolean CreateDeviceAndSurface(HWND hwnd)
{
	PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
	PFN_vkCreateInstance create_instance = get ? (PFN_vkCreateInstance)get(NULL, "vkCreateInstance") : NULL;
	const char *names[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
	if (!create_instance)
	{
		SDL_SetError("Could not load the Vulkan graphics driver");
		return false;
	}
	const VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "SRB2 V1.6.1 Vulkan test",
		.apiVersion = VK_API_VERSION_1_3,
	};
	const char *validation = "VK_LAYER_KHRONOS_validation";
	const boolean validate = getenv("SRB2_VK_VALIDATION") != NULL;
	const VkInstanceCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
		.enabledExtensionCount = sizeof names / sizeof names[0], .ppEnabledExtensionNames = names,
		.enabledLayerCount = validate ? 1 : 0, .ppEnabledLayerNames = validate ? &validation : NULL,
	};
	VkInstance created_instance;
	if (!AllowStart(create_instance(&info, NULL, &created_instance), "Creating the Vulkan instance"))
		return false;
	instance = created_instance;
#define LOAD_INSTANCE(name) qvk##name = (PFN_vk##name)get(instance, "vk" #name);
	INSTANCE_FUNCTIONS(LOAD_INSTANCE)
#undef LOAD_INSTANCE
	PFN_vkCreateWin32SurfaceKHR create_surface = (PFN_vkCreateWin32SurfaceKHR)get(instance, "vkCreateWin32SurfaceKHR");
	const VkWin32SurfaceCreateInfoKHR window_surface = {
		.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, .hinstance = GetModuleHandleW(NULL), .hwnd = hwnd,
	};
	if (!create_surface)
	{
		SDL_SetError("Vulkan Win32 surfaces are unavailable");
		return false;
	}
	VkSurfaceKHR created_surface;
	if (!AllowStart(create_surface(instance, &window_surface, NULL, &created_surface), "Creating the Vulkan surface"))
		return false;
	surface = created_surface;

	UINT32 count = 0;
	if (!AllowStart(qvkEnumeratePhysicalDevices(instance, &count, NULL), "Finding Vulkan devices"))
		return false;
	if (!count)
	{
		SDL_SetError("No Vulkan graphics device found");
		return false;
	}
	VkPhysicalDevice *devices = malloc(count * sizeof *devices);
	if (!devices)
	{
		SDL_OutOfMemory();
		return false;
	}
	if (!AllowStart(qvkEnumeratePhysicalDevices(instance, &count, devices), "Reading Vulkan devices"))
	{
		free(devices);
		return false;
	}
	VkPhysicalDeviceProperties selected;
	VkBool32 anisotropy = VK_FALSE;
	int best = 0;
	for (UINT32 i = 0; i < count; ++i)
	{
		VkPhysicalDeviceProperties props;
		qvkGetPhysicalDeviceProperties(devices[i], &props);
		if (props.apiVersion < VK_API_VERSION_1_3)
			continue;
		VkPhysicalDeviceVulkan13Features core = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
		VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &core};
		qvkGetPhysicalDeviceFeatures2(devices[i], &features);
		if (!core.dynamicRendering)
			continue;
		const int rank = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
		if (rank <= best)
			continue;
		UINT32 num_families = 0;
		VkQueueFamilyProperties families[64];
		qvkGetPhysicalDeviceQueueFamilyProperties(devices[i], &num_families, NULL);
		if (num_families > 64)
			num_families = 64;
		qvkGetPhysicalDeviceQueueFamilyProperties(devices[i], &num_families, families);
		for (UINT32 j = 0; j < num_families; ++j)
		{
			VkBool32 present;
			if (!(families[j].queueFlags & VK_QUEUE_GRAPHICS_BIT))
				continue;
			if (qvkGetPhysicalDeviceSurfaceSupportKHR(devices[i], j, surface, &present) != VK_SUCCESS)
				continue;
			if (present)
			{
				best = rank;
				physical = devices[i];
				selected = props;
				anisotropy = features.features.samplerAnisotropy;
				queue_family = j;
				break;
			}
		}
	}
	free(devices);
	if (!best)
	{
		SDL_SetError("A Vulkan 1.3 graphics device with dynamic rendering and presentation is required");
		return false;
	}

	const float priority = 1.0f;
	const VkDeviceQueueCreateInfo queue_info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = queue_family, .queueCount = 1, .pQueuePriorities = &priority,
	};
	const char *swap_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	const VkPhysicalDeviceVulkan13Features core = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = VK_TRUE,
	};
	const VkPhysicalDeviceFeatures enabled = {.samplerAnisotropy = anisotropy};
	const VkDeviceCreateInfo device_info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &core,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
		.enabledExtensionCount = 1, .ppEnabledExtensionNames = &swap_extension, .pEnabledFeatures = &enabled,
	};
	VkDevice created_device;
	if (!AllowStart(qvkCreateDevice(physical, &device_info, NULL, &created_device), "Creating the Vulkan device"))
		return false;
	device = created_device;
#define LOAD_DEVICE(name) qvk##name = (PFN_vk##name)qvkGetDeviceProcAddr(device, "vk" #name);
	DEVICE_FUNCTIONS(LOAD_DEVICE)
#undef LOAD_DEVICE
	qvkGetDeviceQueue(device, queue_family, 0, &queue);
	qvkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);

	VkFormatProperties texture_format;
	qvkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &texture_format);
	const VkFormatFeatureFlags mip_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT
		| VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	texture_mipmaps = (texture_format.optimalTilingFeatures & mip_features) == mip_features;
	max_anisotropy = anisotropy && texture_mipmaps ? selected.limits.maxSamplerAnisotropy : 1.0f;

	const VkFormat compact_formats[] = {
		VK_FORMAT_A1R5G5B5_UNORM_PACK16, VK_FORMAT_R5G5B5A1_UNORM_PACK16, VK_FORMAT_B5G5R5A1_UNORM_PACK16,
	};
	const VkFormatFeatureFlags compact_features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
		| VK_FORMAT_FEATURE_TRANSFER_DST_BIT | mip_features;
	for (size_t i = 0; i < sizeof compact_formats / sizeof *compact_formats; ++i)
	{
		VkFormatProperties format;
		qvkGetPhysicalDeviceFormatProperties(physical, compact_formats[i], &format);
		if ((format.optimalTilingFeatures & compact_features) == compact_features)
		{
			compact_texture_format = compact_formats[i];
			break;
		}
	}

	const VkFormat depth_formats[] = {
		VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT,
		VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT,
	};
	depth_format = VK_FORMAT_UNDEFINED;
	for (size_t i = 0; i < sizeof depth_formats / sizeof *depth_formats; ++i)
	{
		VkFormatProperties depth;
		qvkGetPhysicalDeviceFormatProperties(physical, depth_formats[i], &depth);
		if (depth.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
		{
			depth_format = depth_formats[i];
			depth_aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
			if (i < 2)
				depth_aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
			break;
		}
	}
	if (depth_format == VK_FORMAT_UNDEFINED)
	{
		SDL_SetError("Vulkan needs a depth attachment");
		return false;
	}

	UINT32 format_count = 0;
	VkSurfaceFormatKHR formats[64];
	if (!AllowStart(qvkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, NULL),
		"Finding Vulkan window formats"))
		return false;
	if (!format_count || format_count > 64)
	{
		SDL_SetError("Unexpected number of Vulkan window formats");
		return false;
	}
	if (!AllowStart(qvkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &format_count, formats),
		"Reading Vulkan window formats"))
		return false;
	for (UINT32 i = 0; i < format_count && !color_format; ++i)
		if (formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
			&& (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM || formats[i].format == VK_FORMAT_R8G8B8A8_UNORM))
			color_format = formats[i].format;
	if (!color_format)
	{
		SDL_SetError("Vulkan needs an 8-bit RGBA window format");
		return false;
	}
	VkFormatProperties color_properties;
	qvkGetPhysicalDeviceFormatProperties(physical, color_format, &color_properties);
	linear_present_supported =
		(color_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;

	VkSurfaceCapabilitiesKHR caps;
	if (!AllowStart(qvkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps),
		"Reading Vulkan surface capabilities"))
		return false;
	if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
	{
		SDL_SetError("The Vulkan surface does not support image copies");
		return false;
	}

	I_OutputMsg("SHIPPROFILE DEVICE Native Vulkan %s, API %u.%u.%u, depth %d\n", selected.deviceName,
		VK_API_VERSION_MAJOR(selected.apiVersion), VK_API_VERSION_MINOR(selected.apiVersion),
		VK_API_VERSION_PATCH(selected.apiVersion), (int)depth_format);
	return true;
}

static void DestroySwapchain(void)
{
	for (UINT32 i = 0; i < swap_count; ++i)
		qvkDestroySemaphore(device, swap_images[i].complete, NULL);
	free(swap_images);
	swap_images = NULL;
	swap_count = 0;
	if (swapchain)
		qvkDestroySwapchainKHR(device, swapchain, NULL);
	swapchain = VK_NULL_HANDLE;
}

static boolean CreateSwapchain(boolean vsync)
{
	VkSurfaceCapabilitiesKHR caps;
	int width, height;
	VK_DrawableSize(&width, &height);
	if (width <= 0 || height <= 0)
		return false;
	CHECK(GetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
	VkExtent2D size = caps.currentExtent;
	if (size.width == UINT32_MAX)
	{
		size.width = max(caps.minImageExtent.width, min((UINT32)width, caps.maxImageExtent.width));
		size.height = max(caps.minImageExtent.height, min((UINT32)height, caps.maxImageExtent.height));
	}
	if (!size.width || !size.height)
		return false;
	if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
		I_Error("Native Vulkan: windows do not support image transfer");

	UINT32 count = 16;
	VkPresentModeKHR modes[16];
	CHECK(GetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, modes));
	present_mode = VK_PRESENT_MODE_FIFO_KHR;
	for (UINT32 i = 0; i < count; ++i)
	{
		if (!vsync && modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR)
		{
			present_mode = modes[i];
			break;
		}
		if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR)
			present_mode = modes[i];
	}

	CHECK(DeviceWaitIdle(device));
	DestroySwapchain();
	const UINT32 image_count = caps.maxImageCount
		? min(caps.maxImageCount, max(3u, caps.minImageCount)) : max(3u, caps.minImageCount);
	const VkCompositeAlphaFlagBitsKHR alpha = (VkCompositeAlphaFlagBitsKHR)
		(caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
	const VkSwapchainCreateInfoKHR info = {
		.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
		.minImageCount = image_count, .imageFormat = color_format, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
		.imageExtent = size, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
		.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
		.compositeAlpha = alpha, .presentMode = present_mode, .clipped = VK_TRUE,
	};
	CHECK(CreateSwapchainKHR(device, &info, NULL, &swapchain));
	CHECK(GetSwapchainImagesKHR(device, swapchain, &swap_count, NULL));
	VkImage images[16];
	if (swap_count > 16)
		I_Error("Native Vulkan: unexpected number of presentation images");
	swap_images = calloc(swap_count, sizeof *swap_images);
	if (!swap_images)
		I_Error("Native Vulkan: out of memory creating presentation images");
	CHECK(GetSwapchainImagesKHR(device, swapchain, &swap_count, images));
	for (UINT32 i = 0; i < swap_count; ++i)
	{
		swap_images[i].image = images[i];
		swap_images[i].complete = Semaphore();
	}
	swap_extent = size;
	swap_invalid = false;
	I_OutputMsg("SHIPPROFILE PRESENT %ux%u %s (%u images)\n", size.width, size.height,
		present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "Immediate" :
		present_mode == VK_PRESENT_MODE_MAILBOX_KHR ? "Mailbox" : "FIFO", swap_count);
	return true;
}

