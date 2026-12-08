// Frame recording, copies and presentation for the Vulkan experiment.

static void LayoutAccess(VkImageLayout layout, VkPipelineStageFlags *stage, VkAccessFlags *access)
{
	switch (layout)
	{
		case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			*stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
			*access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			*stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
			*access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
			*stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			*access = VK_ACCESS_TRANSFER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
			*stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
			*access = VK_ACCESS_TRANSFER_WRITE_BIT;
			break;
		case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
			*stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			*access = VK_ACCESS_SHADER_READ_BIT;
			break;
		case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
			*stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
			*access = 0;
			break;
		default:
			*stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
			*access = 0;
			break;
	}
}

static void TransitionLevels(const vk_image_t *image, VkImageLayout old_layout, VkImageLayout new_layout,
	UINT32 first_level, UINT32 levels)
{
	VkPipelineStageFlags before, after;
	VkImageMemoryBarrier barrier = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.oldLayout = old_layout, .newLayout = new_layout,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image = image->image, .subresourceRange = {image->aspect, first_level, levels, 0, 1},
	};
	LayoutAccess(old_layout, &before, &barrier.srcAccessMask);
	LayoutAccess(new_layout, &after, &barrier.dstAccessMask);
	qvkCmdPipelineBarrier(frame->command, before, after, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static void Transition(vk_image_t *image, VkImageLayout layout)
{
	TransitionLevels(image, image->layout, layout, 0, image->mip_levels);
	image->layout = layout;
}

static VkResult TryStartCommand(VkCommandBuffer command)
{
	const VkCommandBufferBeginInfo begin = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	return qvkBeginCommandBuffer(command, &begin);
}

static void StartCommand(VkCommandBuffer command)
{
	VK_Check(TryStartCommand(command), "Starting command buffer recording");
}

static void ReapTextures(void)
{
	for (unsigned i = 1; retired_texture_count && i < texture_count; ++i)
	{
		vk_texture_t *texture = &textures[i];
		if (texture->retire_serial && texture->retire_serial <= completed_serial)
		{
			DestroyImage(&texture->image);
			texture->retire_serial = 0;
			retired_texture_count--;
			first_free = min(i, first_free);
		}
	}
}

// Reuse or free a frame's staging memory only after all commands using it have completed.
static void ResetUploads(void)
{
	vk_upload_page_t **link = &frame->uploads;
	while (*link)
	{
		vk_upload_page_t *page = *link;
		if (page->used)
			page->idle_frames = 0;
		else if (page != frame->uploads && ++page->idle_frames >= UPLOAD_PAGE_IDLE_FRAMES)
		{
			*link = page->next;
			DestroyUploadPage(page);
			continue;
		}

		page->used = 0;
		link = &page->next;
	}
	frame->upload_page = frame->uploads;
}

static VkResult TryBeginFrame(boolean wait)
{
	if (active_frame)
		return VK_SUCCESS;
	frame = &frames[frame_index];
	if (frame->serial)
	{
		const VkResult result = qvkWaitForFences(device, 1, &frame->done, VK_TRUE, wait ? UINT64_MAX : 0);
		if (result != VK_SUCCESS)
			return result;
		if (frame->serial > completed_serial)
			completed_serial = frame->serial;
		ReapTextures();
	}
	ResetUploads();
	VkResult result = qvkResetCommandBuffer(frame->command, 0);
	if (result != VK_SUCCESS || (result = TryStartCommand(frame->command)) != VK_SUCCESS)
		return result;
	active_frame = true;
	rendering = frame_has_color = false;
	bound_pipeline = VK_NULL_HANDLE;
	bound_image = bound_sampler = bound_lookup = bound_palette = VK_NULL_HANDLE;
	bound_vertices = bound_indices = (vk_upload_slice_t){0};
	matrix_dirty = draw_dirty = portal_dirty = true;
	batch_vertices = NULL;
	return VK_SUCCESS;
}

static void BeginFrame(void)
{
	VK_Check(TryBeginFrame(true), "Starting a frame");
}

static void EndRendering(void)
{
	if (rendering)
	{
		qvkCmdEndRendering(frame->command);
		rendering = false;
	}
}

static VkRect2D ViewportRect(void)
{
	return (VkRect2D){
		.offset = {(int)viewport.x, (int)viewport.y}, .extent = {(UINT32)viewport.width, (UINT32)viewport.height},
	};
}

static void ApplyViewport(void)
{
	const VkRect2D scissor = ViewportRect();
	qvkCmdSetViewport(frame->command, 0, 1, &viewport);
	qvkCmdSetScissor(frame->command, 0, 1, &scissor);
}

static void BeginRendering(void)
{
	BeginFrame();
	if (rendering)
		return;
	const boolean discard_color = frame->color.layout == VK_IMAGE_LAYOUT_UNDEFINED;
	const boolean discard_depth = frame->depth.layout == VK_IMAGE_LAYOUT_UNDEFINED;
	Transition(&frame->color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	Transition(&frame->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
	const VkRenderingAttachmentInfo color = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = frame->color.view,
		.imageLayout = frame->color.layout,
		.loadOp = discard_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color = clear_color,
	};
	const VkRenderingAttachmentInfo depth = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = frame->depth.view,
		.imageLayout = frame->depth.layout,
		.loadOp = discard_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil = {1.0f, 0},
	};
	const VkRenderingInfo info = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, extent},
		.layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth,
		.pStencilAttachment = (depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? &depth : NULL,
	};
	qvkCmdBeginRendering(frame->command, &info);
	ApplyViewport();
	rendering = frame_has_color = true;
}

static boolean UploadFits(const vk_upload_page_t *page, VkDeviceSize size)
{
	const VkDeviceSize offset = (page->used + 15) & ~(VkDeviceSize)15;
	return offset <= page->capacity && size <= page->capacity - offset;
}

static unsigned char *AllocateUpload(size_t size, vk_upload_slice_t *slice)
{
	BeginFrame();
	vk_upload_page_t *page = frame->upload_page;

	if (!UploadFits(page, size))
	{
		vk_upload_page_t **link = &frame->uploads;
		while (*link && !UploadFits(*link, size))
			link = &(*link)->next;

		if (!*link)
		{
			*link = CreateUploadPage(max((VkDeviceSize)size, UPLOAD_PAGE_BYTES));
			if (getenv("SRB2_VK_UPLOAD_DIAGNOSTICS"))
			{
				VkDeviceSize total = 0;
				for (vk_upload_page_t *block = frame->uploads; block; block = block->next)
					total += block->capacity;
				I_OutputMsg("Vulkan upload pages now provide %llu MiB for this frame\n",
					(unsigned long long)(total / (1024 * 1024)));
			}
		}
		frame->upload_page = page = *link;
	}

	slice->buffer = page->buffer.buffer;
	slice->offset = (page->used + 15) & ~(VkDeviceSize)15;
	page->used = slice->offset + size;
	return page->buffer.map + slice->offset;
}

static void VK_ClearBuffer(FBOOLEAN color, FBOOLEAN depth, FRGBAFloat *value)
{
	if (value)
		clear_color = (VkClearColorValue){.float32 = {value->red, value->green, value->blue, value->alpha}};
	BeginRendering();
	VkClearAttachment attachments[2];
	UINT32 count = 0;
	if (color)
		attachments[count++] = (VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.clearValue.color = clear_color};
	if (depth)
		attachments[count++] = (VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
			.clearValue.depthStencil = {1.0f, 0}};
	const VkClearRect rect = {.rect = color ? (VkRect2D){{0, 0}, extent} : ViewportRect(), .layerCount = 1};
	if (count)
		qvkCmdClearAttachments(frame->command, count, attachments, 1, &rect);
}

static void CopyColor(VkImage destination, VkImage source, VkExtent2D size)
{
	const VkImageCopy region = {
		.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
		.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
		.extent = {size.width, size.height, 1},
	};
	qvkCmdCopyImage(frame->command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

static void VK_MakeScreenTexture(int texture)
{
	if ((unsigned)texture >= SCREEN_TEXTURES)
		return;
	// A fade can start before any drawing for this frame. Its source is then the
	// last presented frame, even if the next command buffer is already uploading textures.
	const boolean use_last_frame = !(active_frame && frame_has_color) && last_frame;
	if (use_last_frame)
		BeginFrame();
	else if (!(active_frame && frame_has_color))
		BeginRendering();
	EndRendering();
	vk_image_t *source = use_last_frame ? &last_frame->color : &frame->color;
	vk_image_t *screen = &screen_images[texture];
	if (!screen->image)
		CreateImage(screen, extent.width, extent.height, 1, color_format, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
	if (source->layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
		Transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	Transition(screen, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	CopyColor(screen->image, source->image, extent);
	Transition(screen, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static vk_buffer_t screenshot_buffer;
static VkDeviceSize screenshot_capacity;
static VkCommandBuffer screenshot_command;
static VkFence screenshot_done;

static void DestroyScreenshotReadback(void)
{
	DestroyBuffer(&screenshot_buffer);
	screenshot_capacity = 0;
	if (screenshot_done)
		qvkDestroyFence(device, screenshot_done, NULL);
	if (screenshot_command)
		qvkFreeCommandBuffers(device, command_pool, 1, &screenshot_command);
	screenshot_done = VK_NULL_HANDLE;
	screenshot_command = VK_NULL_HANDLE;
}

static void VK_ReadScreenTexture(int texture, UINT8 *rgb)
{
	(void)texture;
	const size_t pixels = (size_t)extent.width * extent.height;
	if (!last_frame)
	{
		memset(rgb, 0, pixels * 3);
		return;
	}
	if (screenshot_capacity < pixels * 4)
	{
		DestroyBuffer(&screenshot_buffer);
		CreateBuffer(&screenshot_buffer, pixels * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
		screenshot_capacity = pixels * 4;
	}
	if (!screenshot_command)
	{
		const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		screenshot_command = CommandBuffer();
		CHECK(CreateFence(device, &fence, NULL, &screenshot_done));
	}
	else
	{
		CHECK(ResetCommandBuffer(screenshot_command, 0));
		CHECK(ResetFences(device, 1, &screenshot_done));
	}
	const VkBufferImageCopy copy = {
		.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {extent.width, extent.height, 1},
	};
	StartCommand(screenshot_command);
	qvkCmdCopyImageToBuffer(screenshot_command, last_frame->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		screenshot_buffer.buffer, 1, &copy);
	CHECK(EndCommandBuffer(screenshot_command));
	const VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &screenshot_command,
	};
	CHECK(QueueSubmit(queue, 1, &submit, screenshot_done));
	CHECK(WaitForFences(device, 1, &screenshot_done, VK_TRUE, UINT64_MAX));
	const unsigned red = color_format == VK_FORMAT_B8G8R8A8_UNORM ? 2 : 0;
	for (size_t i = 0; i < pixels; ++i)
	{
		rgb[i * 3] = screenshot_buffer.map[i * 4 + red];
		rgb[i * 3 + 1] = screenshot_buffer.map[i * 4 + 1];
		rgb[i * 3 + 2] = screenshot_buffer.map[i * 4 + (2 - red)];
	}
}

static void CopyToSwapchain(VkImage image)
{
	vk_image_t output = {
		.image = image, .layout = VK_IMAGE_LAYOUT_UNDEFINED, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
		.mip_levels = 1,
	};
	Transition(&output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	SDL_Rect view;
	I_GetGameViewport(swap_extent.width, swap_extent.height, &view);
	if (view.x == 0 && view.y == 0 && (UINT32)view.w == swap_extent.width && (UINT32)view.h == swap_extent.height)
	{
		if (swap_extent.width == extent.width && swap_extent.height == extent.height)
		{
			CopyColor(output.image, frame->color.image, extent);
			Transition(&output, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
			return;
		}
	}
	else
	{
		const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		const VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
		qvkCmdClearColorImage(frame->command, output.image, output.layout, &black, 1, &all);
		Transition(&output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	}
	const VkImageBlit blit = {
		.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
		.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
		.srcOffsets = {{0, 0, 0}, {(INT32)extent.width, (INT32)extent.height, 1}},
		.dstOffsets = {{view.x, view.y, 0}, {view.x + view.w, view.y + view.h, 1}},
	};
	const VkFilter filter = linear_present_supported
		&& VID_IsFractionalScale(extent.width, extent.height, view.w, view.h)
		? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	qvkCmdBlitImage(frame->command, frame->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		output.image, output.layout, 1, &blit, filter);
	Transition(&output, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

static VkResult TrySubmitFrame(const VkSubmitInfo *submit)
{
	VkResult result = qvkEndCommandBuffer(frame->command);
	if (result != VK_SUCCESS
	|| (result = qvkResetFences(device, 1, &frame->done)) != VK_SUCCESS
	|| (result = qvkQueueSubmit(queue, 1, submit, frame->done)) != VK_SUCCESS)
		return result;
	frame->serial = ++serial;
	frame_index = (frame_index + 1) % FRAME_COUNT;
	active_frame = false;
	return VK_SUCCESS;
}

static void SubmitFrame(const VkSubmitInfo *submit)
{
	VK_Check(TrySubmitFrame(submit), "Submitting a frame");
}

boolean VK_Present(boolean vsync)
{
	static boolean swap_vsync;
	if (!device)
		return false;
	if (!active_frame || !frame_has_color)
		BeginRendering();
	EndRendering();
	if (frame->color.layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
		Transition(&frame->color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	int width, height;
	VK_DrawableSize(&width, &height);
	const boolean minimized = (SDL_GetWindowFlags(surface_owner) & SDL_WINDOW_MINIMIZED) != 0;
	if (!minimized && (swap_invalid || swap_vsync != vsync || !swapchain
		|| (UINT32)width != swap_extent.width || (UINT32)height != swap_extent.height) && CreateSwapchain(vsync))
		swap_vsync = vsync;

	const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
	VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &frame->command,
	};
	UINT32 index = 0;
	boolean present_frame = false;
	if (swapchain && !swap_invalid && !minimized)
	{
		const VkResult result = qvkAcquireNextImageKHR(device, swapchain, UINT64_MAX, frame->acquired,
			VK_NULL_HANDLE, &index);
		if (result == VK_ERROR_OUT_OF_DATE_KHR)
			swap_invalid = true;
		else
		{
			if (result != VK_SUBOPTIMAL_KHR)
				VK_Check(result, "acquire presentation image");
			CopyToSwapchain(swap_images[index].image);
			submit.waitSemaphoreCount = submit.signalSemaphoreCount = 1;
			submit.pWaitSemaphores = &frame->acquired;
			submit.pWaitDstStageMask = &transfer;
			submit.pSignalSemaphores = &swap_images[index].complete;
			present_frame = true;
		}
	}
	SubmitFrame(&submit);
	last_frame = frame;
	if (present_frame)
	{
		const VkPresentInfoKHR present = {
			.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
			.pWaitSemaphores = &swap_images[index].complete, .swapchainCount = 1,
			.pSwapchains = &swapchain, .pImageIndices = &index,
		};
		const VkResult result = qvkQueuePresentKHR(queue, &present);
		if (result == VK_ERROR_OUT_OF_DATE_KHR)
		{
			swap_invalid = true;
			present_frame = false;
		}
		else if (result != VK_SUBOPTIMAL_KHR)
			VK_Check(result, "present");
	}
	return present_frame;
}

