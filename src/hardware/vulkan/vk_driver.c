// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../doomdef.h"

#include "../../i_video.h"

#ifdef HAVE_NATIVE_VULKAN
#include "vk_device.inc"
#include "vk_frames.inc"
#include "vk_draw.inc"
#include "vk_models.inc"

#include "../../v_video.h"

boolean VK_Prepare(HWND hwnd, SDL_Window *sdl_owner)
{
	if (device && surface_window == hwnd)
		return true;
	if (device)
		VK_Shutdown();
	if (!SDL_Vulkan_LoadLibrary(NULL))
		return false;
	vulkan_library_loaded = true;
	surface_window = hwnd;
	surface_owner = sdl_owner;
	if (CreateDeviceAndSurface(hwnd))
		return true;
	char error[256];
	SDL_strlcpy(error, SDL_GetError(), sizeof error);
	VK_Shutdown();
	SDL_SetError("%s", error);
	return false;
}

boolean VK_InitDrawingResources(void)
{
	if (command_pool)
		return true;
	const VkResult result = CreateDrawingResources();
	if (result == VK_SUCCESS)
		return true;
	VK_Shutdown();
	return AllowStart(result, "Creating Vulkan drawing resources");
}

#define LEVEL_PRELOAD_PIXEL_LIMIT (3u * 1024u * 1024u)
#define LEVEL_PRELOAD_CACHE_BYTES (64u * 1024u * 1024u)
#define LEVEL_PRELOAD_BUDGET_MS 12u

static boolean level_preload_pending, level_preload_active;
static precise_t level_preload_spent, level_preload_budget;
static size_t level_preload_pixels;
static unsigned level_preload_count;

void VK_RequestLevelTexturePreload(void)
{
	level_preload_pending = device && rendermode == render_opengl
		&& cv_glretaintextures.value && !cv_glpaletterendering.value;
}

static boolean BeginLevelTexturePreload(void)
{
	if (!device || active_frame || !cv_glretaintextures.value
	|| cv_glpaletterendering.value || !pLocalPalette
	|| VK_TextureBytes() >= LEVEL_PRELOAD_CACHE_BYTES)
		return false;

	level_preload_pixels = LEVEL_PRELOAD_PIXEL_LIMIT;
	level_preload_budget = LEVEL_PRELOAD_BUDGET_MS * I_GetPrecisePrecision() / 1000;
	level_preload_spent = 0;
	level_preload_count = 0;
	level_preload_active = true;
	return true;
}

void VK_BeginLevelTexturePreload(void)
{
	if (!level_preload_pending)
		return;
	level_preload_pending = false;
	if (rendermode == render_opengl)
		BeginLevelTexturePreload();
}

void VK_ResetSoftwareLevelPreload(void)
{
	if (++software_preload_generation == 0)
		software_preload_generation = 1;
}

boolean VK_CanPrepareSoftwareLevel(void)
{
	return device && rendermode == render_soft && cv_glretaintextures.value;
}

boolean VK_BeginSoftwareLevelPreload(void)
{
	if (!VK_CanPrepareSoftwareLevel() || !BeginLevelTexturePreload())
		return false;
	VK_SetTexturePalette(pLocalPalette);
	return true;
}

boolean VK_LevelPreloadHasBudget(void)
{
	return level_preload_active && level_preload_pixels && level_preload_spent < level_preload_budget;
}

void VK_PreloadLevelTexture(GLMipmap_t *mipmap)
{
	if (!VK_LevelPreloadHasBudget() || !mipmap)
		return;
	if (mipmap->vulkan_downloaded)
	{
		if (rendermode == render_soft)
			textures[mipmap->vulkan_downloaded].software_preload_generation = software_preload_generation;
		return;
	}
	if (!mipmap->data)
		return;

	const size_t pixels = (size_t)mipmap->width * mipmap->height;
	if (!pixels || pixels > level_preload_pixels)
		return;

	const precise_t started = I_GetPreciseTime();
	if (!active_frame)
	{
		if (!VK_InitDrawingResources())
		{
			SDL_ClearError();
			return;
		}
		const VkResult started_frame = TryBeginFrame(false);
		if (started_frame != VK_SUCCESS)
		{
			level_preload_active = false;
			if (started_frame != VK_TIMEOUT)
				VK_Shutdown();
			return;
		}
		VK_SetTexturePalette(pLocalPalette);
	}

	const FBITFIELD original_flags = mipmap->flags;
	const VkResult result = TryUpdateTexture(mipmap);
	mipmap->flags = original_flags;
	level_preload_spent += I_GetPreciseTime() - started;
	if (result == VK_SUCCESS)
	{
		if (rendermode == render_soft)
			textures[mipmap->vulkan_downloaded].software_preload_generation = software_preload_generation;
		level_preload_pixels -= pixels;
		level_preload_count++;
	}
	else
	{
		level_preload_budget = 0;
		if (result == VK_ERROR_DEVICE_LOST)
			VK_Shutdown();
	}
}

void VK_EndLevelTexturePreload(void)
{
	if (!level_preload_active)
		return;

	level_preload_active = false;
	if (!active_frame)
		return;

	const precise_t started = I_GetPreciseTime();
	const VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
		.pCommandBuffers = &frame->command,
	};
	if (TrySubmitFrame(&submit) != VK_SUCCESS)
	{
		VK_Shutdown();
		return;
	}
	current_texture = 0;
	if (getenv("SRB2_VK_TEXTURE_PROFILE"))
		I_OutputMsg("Vulkan map preload uploaded %u textures in %.1f ms of CPU work.\n",
			level_preload_count, (level_preload_spent + I_GetPreciseTime() - started)
				* (1000.0 / I_GetPrecisePrecision()));
}

void VK_SetMode(int width, int height)
{
	if (extent.width == (UINT32)width && extent.height == (UINT32)height)
		return;
	if (active_frame)
		VK_Present(cv_vidwait.value != 0);
	CHECK(DeviceWaitIdle(device));
	last_frame = NULL;
	extent = (VkExtent2D){(UINT32)width, (UINT32)height};
	for (unsigned i = 0; i < FRAME_COUNT; ++i)
	{
		DestroyImage(&frames[i].color);
		DestroyImage(&frames[i].depth);
		CreateImage(&frames[i].color, extent.width, extent.height, 1, color_format, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
		CreateImage(&frames[i].depth, extent.width, extent.height, 1, depth_format, depth_aspect,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
	}
	VK_FlushScreen();
	VK_Clip(0, 0, width, height, NZCLIP_PLANE);
	VK_SetTransform(NULL);
	swap_invalid = true;
}

void VK_DrawableSize(int *width, int *height)
{
	RECT bounds = {0};
	if (surface_window)
		GetClientRect(surface_window, &bounds);
	*width = bounds.right;
	*height = bounds.bottom;
}

void VK_WaitForPresentedFrame(void)
{
	if (last_frame)
		CHECK(WaitForFences(device, 1, &last_frame->done, VK_TRUE, UINT64_MAX));
}

float VK_MaxAnisotropy(void)
{
	return max_anisotropy;
}

boolean VK_HasVisuportals(void)
{
	return (depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
}

boolean VK_VSyncProvidesPacing(void)
{
	return cv_vidwait.value && present_mode == VK_PRESENT_MODE_FIFO_KHR;
}

void VK_Park(void)
{
	if (!device)
		return;
	if (active_frame)
	{
		EndRendering();
		const VkSubmitInfo submit = {
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
			.pCommandBuffers = &frame->command,
		};
		SubmitFrame(&submit);
	}
	CHECK(DeviceWaitIdle(device));
	completed_serial = serial;
	ReapTextures();
	last_frame = NULL;
	current_texture = 0;
	for (unsigned i = 0; i < SCREEN_TEXTURES; ++i)
		DestroyImage(&screen_images[i]);
	for (unsigned i = 0; i < FRAME_COUNT; ++i)
	{
		vk_upload_page_t *page = frames[i].uploads->next;
		frames[i].uploads->next = NULL;
		frames[i].upload_page = frames[i].uploads;
		while (page)
		{
			vk_upload_page_t *next = page->next;
			DestroyUploadPage(page);
			page = next;
		}
	}
}

void VK_Shutdown(void)
{
	level_preload_pending = level_preload_active = false;
	if (device)
	{
		qvkDeviceWaitIdle(device);
		DestroyScreenshotReadback();
		DestroySwapchain();
		for (unsigned i = 0; i < texture_count; ++i)
		{
			if (textures[i].owner)
				textures[i].owner->vulkan_downloaded = 0;
			DestroyImage(&textures[i].image);
		}
		for (unsigned i = 0; i < SCREEN_TEXTURES; ++i)
			DestroyImage(&screen_images[i]);
		DestroyImage(&white);
		DestroyImage(&palette_lookup);
		DestroyImage(&screen_palette);
		for (unsigned i = 0; i < FRAME_COUNT; ++i)
		{
			DestroyImage(&frames[i].color);
			DestroyImage(&frames[i].depth);
			vk_upload_page_t *page = frames[i].uploads;
			while (page)
			{
				vk_upload_page_t *next = page->next;
				DestroyUploadPage(page);
				page = next;
			}
			qvkDestroySemaphore(device, frames[i].acquired, NULL);
			qvkDestroyFence(device, frames[i].done, NULL);
		}
		qvkDestroyCommandPool(device, command_pool, NULL);
		for (unsigned i = 0; i < pipeline_count; ++i)
			qvkDestroyPipeline(device, pipelines[i].pipeline, NULL);
		qvkDestroyPipelineCache(device, pipeline_cache, NULL);
		qvkDestroyShaderModule(device, wipe_shader, NULL);
		qvkDestroyShaderModule(device, lighting_shader, NULL);
		qvkDestroyShaderModule(device, palette_shader, NULL);
		qvkDestroyShaderModule(device, fragment_shader, NULL);
		qvkDestroyShaderModule(device, sky_shader, NULL);
		qvkDestroyShaderModule(device, vertex_shader, NULL);
		qvkDestroyPipelineLayout(device, pipeline_layout, NULL);
		for (unsigned i = 0; i < SAMPLER_COUNT; ++i)
			qvkDestroySampler(device, sampler_handles[i], NULL);
		qvkDestroyDescriptorPool(device, descriptor_pool, NULL);
		qvkDestroyDescriptorSetLayout(device, sampler_layout, NULL);
		qvkDestroyDescriptorSetLayout(device, image_layout, NULL);
		qvkDestroyDevice(device, NULL);
		device = VK_NULL_HANDLE;
	}
	if (surface)
		qvkDestroySurfaceKHR(instance, surface, NULL);
	if (instance)
		qvkDestroyInstance(instance, NULL);
	surface = VK_NULL_HANDLE;
	instance = VK_NULL_HANDLE;
	surface_window = NULL;
	surface_owner = NULL;
	if (vulkan_library_loaded)
	{
		SDL_Vulkan_UnloadLibrary();
		vulkan_library_loaded = false;
	}
	physical = VK_NULL_HANDLE;
	color_format = compact_texture_format = VK_FORMAT_UNDEFINED;
	extent = (VkExtent2D){0, 0};
	command_pool = VK_NULL_HANDLE;
	pipeline_cache = VK_NULL_HANDLE;
	pipeline_layout = VK_NULL_HANDLE;
	vertex_shader = sky_shader = fragment_shader = wipe_shader = lighting_shader = palette_shader = VK_NULL_HANDLE;
	descriptor_pool = VK_NULL_HANDLE;
	image_layout = sampler_layout = VK_NULL_HANDLE;
	memset(sampler_handles, 0, sizeof sampler_handles);
	memset(samplers, 0, sizeof samplers);
	texture_mipmaps = false;
	max_anisotropy = 1.0f;
	memset(frames, 0, sizeof frames);
	memset(textures, 0, sizeof textures);
	free(texture_decode_buffer);
	texture_decode_buffer = NULL;
	texture_decode_capacity = 0;
	memset(texture_palette, 0, sizeof texture_palette);
	frame = last_frame = NULL;
	frame_index = pipeline_count = current_texture = 0;
	last_pipeline = NULL;
	first_free = texture_count = 1;
	retired_texture_count = 0;
	depth_aspect = 0;
	portal_enabled = false;
	serial = completed_serial = 0;
	active_frame = rendering = frame_has_color = split_view = false;
	color_write = true;
	clear_color = (VkClearColorValue){0};
}

static boolean VK_NoShaders(void) { return false; }
static void VK_NoState(FBITFIELD flags) { (void)flags; }
static void VK_NoPostImg(float points[SCREENVERTS][SCREENVERTS][2]) { (void)points; }
static void VK_NoShaderSource(int slot, char *code, hwdshaderstage_t stage) { (void)slot; (void)code; (void)stage; }
static boolean VK_NoShaderCompile(int slot) { (void)slot; return false; }
static void VK_SetShader(int slot)
{
	switch (slot)
	{
		case SHADER_FLOOR: shader_effect = VK_LIGHT_FLOOR; break;
		case SHADER_WALL:
		case SHADER_SPRITE:
		case SHADER_MODEL: shader_effect = VK_LIGHT_WALL; break;
		case SHADER_WATER: shader_effect = VK_LIGHT_WATER; break;
		case SHADER_FOG: shader_effect = VK_LIGHT_FOG; break;
		case SHADER_PALETTE_POSTPROCESS: shader_effect = VK_LIGHT_PALETTE; break;
		case SHADER_UI_COLORMAP_FADE: shader_effect = VK_LIGHT_COLORMAP; break;
		default: shader_effect = VK_LIGHT_NONE; break;
	}
}

static void VK_UnSetShader(void)
{
	shader_effect = VK_LIGHT_NONE;
}

static void VK_SetShaderInfo(hwdshaderinfo_t info, INT32 value)
{
	if (info == HWD_SHADERINFO_LEVELTIME)
		shader_time = (float)(value - 1) / TICRATE;
}

static void UploadPaletteImage(vk_image_t *image, UINT32 width, UINT32 height,
	VkFormat format, const void *data, unsigned bytes_per_pixel)
{
	vk_upload_slice_t slice;
	const size_t size = (size_t)width * height * bytes_per_pixel;
	memcpy(AllocateUpload(size, &slice), data, size);
	Upload(image, width, height, 1, format, &slice);
}

static void VK_SetPaletteLookup(UINT8 *lut)
{
	UploadPaletteImage(&palette_lookup, HWR_PALETTE_LUT_SIZE * HWR_PALETTE_LUT_SIZE, HWR_PALETTE_LUT_SIZE,
		VK_FORMAT_R8_UNORM, lut, 1);
}

static void VK_SetScreenPalette(RGBA_t *palette)
{
	UploadPaletteImage(&screen_palette, 256, 1, VK_FORMAT_R8G8B8A8_UNORM, palette, sizeof *palette);
}

static void VK_UpdateLightTable(UINT32 id, RGBA_t *table)
{
	UploadPaletteImage(&textures[id].image, 256, 32, VK_FORMAT_R8G8B8A8_UNORM, table, sizeof *table);
}

static UINT32 VK_CreateLightTable(RGBA_t *table)
{
	const unsigned id = ReserveTexture();
	textures[id].light_table = true;
	VK_UpdateLightTable(id, table);
	return id;
}

static void VK_ClearLightTables(void)
{
	for (unsigned i = 1; i < texture_count; ++i)
		if (textures[i].light_table)
			RetireTexture(i);
}
static void VK_NoModelVBO(model_t *mesh) { (void)mesh; }

void VK_BindDriver(void)
{
	HWD = (struct hwdriver_s){
		.pfnSetTexturePalette = VK_SetTexturePalette,
		.pfnDraw2DLine = VK_DrawLine,
		.pfnDrawPolygon = VK_DrawPolygon,
		.pfnDrawIndexedTriangles = VK_DrawIndexed,
		.pfnRenderSkyDome = VK_Sky,
		.pfnSetBlend = VK_NoState,
		.pfnClearBuffer = VK_ClearBuffer,
		.pfnSetTexture = VK_SetTexture,
		.pfnUpdateTexture = VK_UpdateTexture,
		.pfnDeleteTexture = VK_DeleteCachedTexture,
		.pfnReadScreenTexture = VK_ReadScreenTexture,
		.pfnGClipRect = VK_Clip,
		.pfnClearMipMapCache = VK_ClearTextureCache,
		.pfnSetSpecialState = VK_Special,
		.pfnDrawModel = VK_DrawModel,
		.pfnCreateModelVBOs = VK_NoModelVBO,
		.pfnSetTransform = VK_SetTransform,
		.pfnGetTextureUsed = VK_TextureBytes,
		.pfnPostImgRedraw = VK_NoPostImg,
		.pfnFlushScreenTextures = VK_FlushScreen,
		.pfnDoScreenWipe = VK_Wipe,
		.pfnDrawScreenTexture = VK_DrawScreen,
		.pfnMakeScreenTexture = VK_MakeScreenTexture,
		.pfnDrawScreenFinalTexture = VK_DrawFinal,
		.pfnInitShaders = VK_NoShaders,
		.pfnLoadShader = VK_NoShaderSource,
		.pfnCompileShader = VK_NoShaderCompile,
		.pfnSetShader = VK_SetShader,
		.pfnUnSetShader = VK_UnSetShader,
		.pfnSetShaderInfo = VK_SetShaderInfo,
		.pfnSetPaletteLookup = VK_SetPaletteLookup,
		.pfnCreateLightTable = VK_CreateLightTable,
		.pfnUpdateLightTable = VK_UpdateLightTable,
		.pfnClearLightTables = VK_ClearLightTables,
		.pfnSetScreenPalette = VK_SetScreenPalette,
	};
}
#endif

