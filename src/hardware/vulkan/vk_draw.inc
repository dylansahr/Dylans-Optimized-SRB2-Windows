// Draw state and the SRB2 hardware driver entry points.

static void Identity(float m[16])
{
	memset(m, 0, sizeof(float) * 16);
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void Multiply(float out[16], const float a[16], const float b[16])
{
	float result[16];
	for (unsigned col = 0; col < 4; ++col)
		for (unsigned row = 0; row < 4; ++row)
			result[col * 4 + row] = a[row] * b[col * 4] + a[row + 4] * b[col * 4 + 1]
				+ a[row + 8] * b[col * 4 + 2] + a[row + 12] * b[col * 4 + 3];
	memcpy(out, result, sizeof result);
}

static void Rotate(float m[16], float angle, unsigned axis)
{
	if (fabsf(angle) < FLT_EPSILON)
		return;
	const float radians = angle * (float)(M_PI / 180.0);
	const float c = cosf(radians), s = sinf(radians);
	float r[16];
	Identity(r);
	const unsigned a = (axis + 1) % 3, b = (axis + 2) % 3;
	r[a * 4 + a] = r[b * 4 + b] = c;
	r[a * 4 + b] = s;
	r[b * 4 + a] = -s;
	Multiply(m, m, r);
}

static void Translate(float m[16], float x, float y, float z)
{
	for (unsigned row = 0; row < 4; ++row)
		m[12 + row] += m[row] * x + m[4 + row] * y + m[8 + row] * z;
}

static void UpdateMatrix(void)
{
	Multiply(draw_parameters.matrix, projection, model);
	matrix_dirty = true;
}

static void Perspective(float fov, float aspect, float offset_x, float offset_y)
{
	const float far_plane = 131072.0f;
	const float radians = fov * (float)(M_PI / 360.0);
	const float cotangent = cosf(radians) / sinf(radians);
	memset(projection, 0, sizeof projection);
	projection[0] = cotangent / aspect;
	projection[5] = cotangent;
	projection[8] = -offset_x;
	projection[9] = -offset_y;
	projection[10] = -(far_plane + near_plane) / (far_plane - near_plane);
	projection[11] = -1;
	projection[14] = -2.0f * near_plane * far_plane / (far_plane - near_plane);
	UpdateMatrix();
}

static void VK_SetTransform(FTransform *transform)
{
	float fov = 90.0f, x = 0, y = 0;
	Identity(model);
	model[10] = -1;
	view_reversed = transform && (transform->flip ^ transform->mirror);
	if (transform)
	{
		fov = transform->fovxangle;
		split_view = transform->splitscreen != 0;
		model[0] = transform->mirror ? -transform->scalex : transform->scalex;
		model[5] = transform->flip && !transform->mirror ? -transform->scaley : transform->scaley;
		model[10] = -transform->scalez;
		if (transform->roll)
			Rotate(model, transform->rollangle, 2);
		Rotate(model, transform->anglex, 0);
		Rotate(model, transform->angley + 270.0f, 1);
		Translate(model, -transform->x, -transform->z, -transform->y);
		if (viewport.width > 0 && viewport.height > 0)
		{
			x = 1.0f / viewport.width;
			y = -1.0f / viewport.height;
		}
		if (transform->shearing)
			y -= (transform->flip ? -2.0f : 2.0f) * transform->viewaiming / BASEVIDHEIGHT;
	}
	if (split_view)
		fov = (float)(atan(tan(fov * M_PI / 360.0) * 0.8) * 360.0 / M_PI);
	Perspective(fov, split_view ? 2.0f : 1.0f, x, y);
}

static void VK_Clip(INT32 minx, INT32 miny, INT32 maxx, INT32 maxy, float nearclip)
{
	viewport = (VkViewport){(float)minx, (float)miny, (float)(maxx - minx), (float)(maxy - miny), 0, 1};
	near_plane = nearclip;
	Perspective(90.0f, 1.0f, 0, 0);
	if (rendering)
		ApplyViewport();
}

static unsigned TryReserveTexture(void)
{
	while (first_free < MAX_TEXTURES && textures[first_free].image.image)
		++first_free;
	if (first_free == MAX_TEXTURES)
		return 0;
	const unsigned id = first_free++;
	texture_count = max(texture_count, id + 1);
	return id;
}

static unsigned ReserveTexture(void)
{
	const unsigned id = TryReserveTexture();
	if (!id)
		I_Error("Native Vulkan exceeded its texture capacity");
	return id;
}

static void RetireTexture(unsigned id)
{
	vk_texture_t *texture = &textures[id];
	texture->owner = NULL;
	texture->light_table = false;
	texture->software_preload_generation = 0;
	texture->retire_serial = serial + (active_frame ? 1 : 0);
	if (texture->retire_serial <= completed_serial)
	{
		DestroyImage(&texture->image);
		texture->retire_serial = 0;
		first_free = min(id, first_free);
	}
	else
		retired_texture_count++;
	if (current_texture == id)
		current_texture = 0;
}

void VK_DeleteCachedTexture(GLMipmap_t *mipmap)
{
	if (!mipmap->vulkan_downloaded)
		return;
	RetireTexture(mipmap->vulkan_downloaded);
	mipmap->vulkan_downloaded = 0;
}

static void ClearTextureCache(boolean keep_software_preload)
{
	for (unsigned i = 1; i < texture_count; ++i)
	{
		if (!textures[i].owner)
			continue;
		if (keep_software_preload && software_preload_generation
		&& textures[i].software_preload_generation == software_preload_generation)
			continue;
		VK_DeleteCachedTexture(textures[i].owner);
	}
}

void VK_ClearTextureCache(void)
{
	ClearTextureCache(false);
}

void VK_ClearTextureCacheForLevelSwitch(void)
{
	ClearTextureCache(true);
}

static void Upload(vk_image_t *image, UINT32 width, UINT32 height, UINT32 mip_levels,
	VkFormat format, const vk_upload_slice_t *source)
{
	EndRendering();
	if (!image->image)
	{
		VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		if (mip_levels > 1)
			usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		CreateImage(image, width, height, mip_levels, format, VK_IMAGE_ASPECT_COLOR_BIT, usage);
	}
	Transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	const VkBufferImageCopy copy = {
		.bufferOffset = source->offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
		.imageExtent = {width, height, 1},
	};
	qvkCmdCopyBufferToImage(frame->command, source->buffer, image->image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	Transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	image->mips_ready = false;
}

static UINT32 TextureMipLevels(const GLMipmap_t *mipmap)
{
	const unsigned flags = mipmap->flags;
	const boolean world = (flags & TF_WRAPXY) == TF_WRAPXY;
	const boolean sprite = (flags & TF_SPRITE) != 0;
	if (!texture_mipmaps || (!world && !sprite) || ((flags & TF_TRANSPARENT) && !sprite))
		return 1;

	UINT32 levels = 1;
	for (UINT32 size = max(mipmap->width, mipmap->height); size > 1 && levels < TEXTURE_MAX_MIP_LEVELS; size >>= 1)
		++levels;
	return levels;
}

static void GenerateMipmaps(vk_image_t *image)
{
	EndRendering();
	Transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	INT32 width = image->width;
	INT32 height = image->height;
	for (UINT32 level = 1; level < image->mip_levels; ++level)
	{
		TransitionLevels(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, level - 1, 1);
		const INT32 next_width = max(1, width / 2);
		const INT32 next_height = max(1, height / 2);
		const VkImageBlit blit = {
			.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1},
			.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1},
			.srcOffsets = {{0, 0, 0}, {width, height, 1}},
			.dstOffsets = {{0, 0, 0}, {next_width, next_height, 1}},
		};
		qvkCmdBlitImage(frame->command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
		width = next_width;
		height = next_height;
	}
	const VkImageLayout sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	TransitionLevels(image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sampled, 0, image->mip_levels - 1);
	TransitionLevels(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, sampled, image->mip_levels - 1, 1);
	image->layout = sampled;
	image->mips_ready = true;
}

static void DecodeTexture(GLMipmap_t *mipmap, RGBA_t *destination, size_t pixels)
{
	const UINT8 *source = mipmap->data;
	boolean transparent = (mipmap->flags & TF_TRANSPARENT) != 0;
	if (mipmap->format == GL_TEXFMT_RGBA)
	{
		memcpy(destination, source, pixels * sizeof *destination);
		if (!(mipmap->flags & (TF_OPAQUE | TF_TRANSPARENT)))
			for (size_t i = 0; i < pixels && !transparent; ++i)
				transparent = !destination[i].s.alpha;
	}
	else
	{
		const boolean chroma = (mipmap->flags & TF_CHROMAKEYED) != 0;
		for (size_t i = 0; i < pixels; ++i)
		{
			RGBA_t color;
			const UINT8 value = *source++;
			switch (mipmap->format)
			{
				case GL_TEXFMT_AP_88:
				case GL_TEXFMT_P_8:
					color = chroma && value == HWR_PATCHES_CHROMAKEY_COLORINDEX
						? (RGBA_t){.rgba = 0} : texture_palette[value];
					if (mipmap->format == GL_TEXFMT_AP_88)
					{
						if (!chroma)
							color.s.alpha = *source;
						++source;
					}
					break;
				case GL_TEXFMT_ALPHA_INTENSITY_88:
					color = (RGBA_t){.s = {value, value, value, *source++}};
					break;
				case GL_TEXFMT_ALPHA_8:
					color = (RGBA_t){.s = {255, 255, 255, value}};
					break;
				default:
					I_Error("Native Vulkan: unsupported texture format %d", mipmap->format);
					color.rgba = 0;
			}
			destination[i] = color;
			transparent = transparent || !color.s.alpha;
		}
	}
	mipmap->flags |= transparent ? TF_TRANSPARENT : TF_OPAQUE;
	if (!transparent || !(mipmap->flags & TF_SPRITE))
		return;
	const unsigned width = mipmap->width, height = mipmap->height;
	for (unsigned y = 0; y < height; ++y)
		for (unsigned x = 0; x < width; ++x)
		{
			RGBA_t *pixel = &destination[y * width + x];
			if (pixel->s.alpha)
				continue;
			const RGBA_t *neighbor = NULL;
			if (x && pixel[-1].s.alpha)
				neighbor = &pixel[-1];
			else if (x + 1 < width && pixel[1].s.alpha)
				neighbor = &pixel[1];
			else if (y && (pixel - width)->s.alpha)
				neighbor = pixel - width;
			else if (y + 1 < height && (pixel + width)->s.alpha)
				neighbor = pixel + width;
			if (neighbor)
			{
				*pixel = *neighbor;
				pixel->s.alpha = 0;
			}
		}
}

static const RGBA_t *TextureUploadPixels(GLMipmap_t *mipmap, size_t pixels)
{
	if (mipmap->format == GL_TEXFMT_RGBA)
	{
		const RGBA_t *rgba = mipmap->data;
		if (!(mipmap->flags & (TF_OPAQUE | TF_TRANSPARENT)))
		{
			boolean transparent = false;
			for (size_t i = 0; i < pixels && !transparent; ++i)
				transparent = !rgba[i].s.alpha;
			mipmap->flags |= transparent ? TF_TRANSPARENT : TF_OPAQUE;
		}
		if ((mipmap->flags & (TF_TRANSPARENT | TF_SPRITE)) != (TF_TRANSPARENT | TF_SPRITE))
			return rgba;
	}

	// Palette conversion and sprite edge padding read neighboring pixels. Keep those reads
	// in normal CPU memory because Vulkan's mapped upload memory can be write-combined.
	if (texture_decode_capacity < pixels)
	{
		RGBA_t *buffer = realloc(texture_decode_buffer, pixels * sizeof *buffer);
		if (!buffer)
			return NULL;
		texture_decode_buffer = buffer;
		texture_decode_capacity = pixels;
	}
	DecodeTexture(mipmap, texture_decode_buffer, pixels);
	return texture_decode_buffer;
}

static void CopyTexturePixels(void *staging, const RGBA_t *pixels, size_t count, boolean compact, VkFormat format)
{
	if (!compact)
	{
		memcpy(staging, pixels, count * sizeof *pixels);
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const UINT16 r = (pixels[i].s.red * 31u + 127u) / 255u;
		const UINT16 g = (pixels[i].s.green * 31u + 127u) / 255u;
		const UINT16 b = (pixels[i].s.blue * 31u + 127u) / 255u;
		const UINT16 a = pixels[i].s.alpha >> 7;
		switch (format)
		{
			case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
				((UINT16 *)staging)[i] = (a << 15) | (r << 10) | (g << 5) | b;
				break;
			case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
				((UINT16 *)staging)[i] = (r << 11) | (g << 6) | (b << 1) | a;
				break;
			case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
				((UINT16 *)staging)[i] = (b << 11) | (g << 6) | (r << 1) | a;
				break;
			default:
				((RGBA_t *)staging)[i] = (RGBA_t){.s = {(r * 255u + 15u) / 31u,
					(g * 255u + 15u) / 31u, (b * 255u + 15u) / 31u, a * 255u}};
				break;
		}
	}
}

static VkResult TryUpdateTexture(GLMipmap_t *mipmap)
{
	const boolean measure = getenv("SRB2_VK_TEXTURE_PROFILE") != NULL;
	const precise_t started = measure ? I_GetPreciseTime() : 0;
	if (!mipmap || !mipmap->data || !mipmap->width || !mipmap->height)
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	vk_upload_slice_t source;
	const size_t pixels = (size_t)mipmap->width * mipmap->height;
	const boolean compact = !mipmap->truecolor_png && cv_scr_depth.value <= 16
		&& (mipmap->format == GL_TEXFMT_RGBA
		|| mipmap->format == GL_TEXFMT_P_8 || mipmap->format == GL_TEXFMT_AP_88);
	const boolean packed = compact && compact_texture_format != VK_FORMAT_UNDEFINED;
	const VkFormat format = packed ? compact_texture_format : VK_FORMAT_R8G8B8A8_UNORM;
	unsigned char *staging = AllocateUpload(pixels * (packed ? sizeof(UINT16) : sizeof(RGBA_t)), &source);
	const precise_t staged = measure ? I_GetPreciseTime() : 0;
	const RGBA_t *decoded = TextureUploadPixels(mipmap, pixels);
	if (!decoded)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	CopyTexturePixels(staging, decoded, pixels, compact, format);
	const precise_t decoded_at = measure ? I_GetPreciseTime() : 0;
	const UINT32 mip_levels = TextureMipLevels(mipmap);
	unsigned id = mipmap->vulkan_downloaded;
	if (id && (textures[id].image.width != mipmap->width || textures[id].image.height != mipmap->height
		|| textures[id].image.mip_levels != mip_levels))
	{
		VK_DeleteCachedTexture(mipmap);
		id = 0;
	}
	if (!id)
	{
		id = TryReserveTexture();
		if (!id)
			return VK_ERROR_OUT_OF_POOL_MEMORY;

		const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
			| (mip_levels > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
		const VkResult result = TryCreateImage(&textures[id].image, mipmap->width, mipmap->height,
			mip_levels, format, VK_IMAGE_ASPECT_COLOR_BIT, usage);
		if (result != VK_SUCCESS)
		{
			first_free = min(id, first_free);
			return result;
		}
	}
	vk_texture_t *texture = &textures[id];
	texture->owner = mipmap;
	texture->flags = mipmap->flags;
	Upload(&texture->image, mipmap->width, mipmap->height, mip_levels, format, &source);
	if (measure)
	{
		const precise_t ended = I_GetPreciseTime();
		const double ms = 1000.0 / I_GetPrecisePrecision();
		if ((ended - started) * ms >= 2.0)
			I_OutputMsg("VKTEXPROFILE upload %ux%u staging=%.3f decode=%.3f image=%.3f\n",
				mipmap->width, mipmap->height, (staged - started) * ms,
				(decoded_at - staged) * ms, (ended - decoded_at) * ms);
	}
	mipmap->vulkan_downloaded = current_texture = id;
	return VK_SUCCESS;
}

static void VK_UpdateTexture(GLMipmap_t *mipmap)
{
	VK_Check(TryUpdateTexture(mipmap), "Uploading a texture");
}

static void VK_SetTexture(GLMipmap_t *mipmap)
{
	if (mipmap && !mipmap->vulkan_downloaded)
		VK_UpdateTexture(mipmap);
	else
		current_texture = mipmap ? mipmap->vulkan_downloaded : 0;
}

static void VK_SetTexturePalette(RGBA_t *palette)
{
	if (memcmp(texture_palette, palette, sizeof texture_palette))
	{
		for (unsigned i = 1; i < texture_count; ++i)
			if (textures[i].owner && !(textures[i].owner->flags & TF_PALETTE_INDEPENDENT))
				VK_DeleteCachedTexture(textures[i].owner);
		memcpy(texture_palette, palette, sizeof texture_palette);
	}
}

static vk_image_t *WhiteTexture(void)
{
	if (!white.image)
	{
		vk_upload_slice_t source;
		memset(AllocateUpload(sizeof(RGBA_t), &source), 255, sizeof(RGBA_t));
		Upload(&white, 1, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, &source);
	}
	return &white;
}

static VkPipeline Pipeline(FBITFIELD flags, VkPrimitiveTopology topology, vk_draw_kind_t kind,
	boolean lighting, boolean paletted)
{
	const boolean model_draw = kind == VK_DRAW_MODEL || kind == VK_DRAW_MODEL_REVERSED;
	const boolean vertex_colors = kind == VK_DRAW_SKY || model_draw;
	const unsigned key = (flags & (PF_Blending | PF_Occlude | PF_NoDepthTest | PF_Decal | PF_Invisible))
		| ((unsigned)topology << 21) | ((unsigned)kind << 25) | ((unsigned)lighting << 29) | ((unsigned)paletted << 30);
	if (last_pipeline && last_pipeline->key == key)
		return last_pipeline->pipeline;

	for (unsigned i = 0; i < pipeline_count; ++i)
	{
		if (pipelines[i].key == key)
		{
			last_pipeline = &pipelines[i];
			return last_pipeline->pipeline;
		}
	}
	if (pipeline_count == MAX_PIPELINES)
		I_Error("Native Vulkan experiment exceeded its pipeline capacity");

	const VkPipelineShaderStageCreateInfo stages[] = {
		{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
			.module = vertex_colors ? sky_shader : vertex_shader, .pName = "main"},
		{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = kind == VK_DRAW_WIPE ? wipe_shader :
				paletted ? palette_shader : lighting ? lighting_shader : fragment_shader,
			.pName = "main"},
	};
	const VkVertexInputBindingDescription binding = {
		.binding = 0, .stride = vertex_colors ? sizeof(gl_skyvertex_t) : sizeof(FOutVector),
		.inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
	};
	const VkVertexInputAttributeDescription attrs[] = {
		{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(FOutVector, x)},
		{1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(FOutVector, s)},
		{2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gl_skyvertex_t, r)},
	};
	const VkPipelineVertexInputStateCreateInfo vertex = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1,
		.pVertexBindingDescriptions = &binding, .vertexAttributeDescriptionCount = vertex_colors ? 3 : 2,
		.pVertexAttributeDescriptions = attrs,
	};
	const VkPipelineInputAssemblyStateCreateInfo assembly = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = topology,
	};
	const VkPipelineViewportStateCreateInfo view = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
	};
	const VkPipelineRasterizationStateCreateInfo raster = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode = kind == VK_DRAW_MODEL_REVERSED ? VK_CULL_MODE_FRONT_BIT
			: model_draw ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f,
		.depthBiasEnable = (flags & PF_Decal) != 0, .depthBiasConstantFactor = -1, .depthBiasSlopeFactor = -1,
	};
	const VkPipelineMultisampleStateCreateInfo samples = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};
	const VkPipelineDepthStencilStateCreateInfo depth = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE,
		.depthWriteEnable = (flags & PF_Occlude) != 0,
		.front.compareMask = 0xff, .back.compareMask = 0xff,
		.depthCompareOp = (flags & PF_NoDepthTest) ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_LESS_OR_EQUAL,
	};
	VkPipelineColorBlendAttachmentState attachment = {
		.colorWriteMask = (flags & PF_Invisible) ? 0 : VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
			| VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
		.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
		.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
	};
	switch (flags & PF_Blending)
	{
		case PF_Masked:
			attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			break;
		case PF_Translucent:
			break;
		case PF_Environment:
			attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			break;
		case PF_Additive:
		case PF_Subtractive:
		case PF_ReverseSubtract:
			attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
			if (flags & PF_Subtractive)
				attachment.colorBlendOp = VK_BLEND_OP_SUBTRACT;
			else if (flags & PF_ReverseSubtract)
				attachment.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
			break;
		case PF_Multiplicative:
			attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
			attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			break;
		case PF_Fog:
			attachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
			break;
		default:
			attachment.blendEnable = VK_FALSE;
			break;
	}
	attachment.srcAlphaBlendFactor = attachment.srcColorBlendFactor == VK_BLEND_FACTOR_DST_COLOR
		? VK_BLEND_FACTOR_DST_ALPHA : attachment.srcColorBlendFactor;
	attachment.dstAlphaBlendFactor = attachment.dstColorBlendFactor == VK_BLEND_FACTOR_SRC_COLOR
		? VK_BLEND_FACTOR_SRC_ALPHA : attachment.dstColorBlendFactor;
	attachment.alphaBlendOp = attachment.colorBlendOp;
	const VkPipelineColorBlendStateCreateInfo blend = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &attachment,
	};
	const VkDynamicState dynamic_states[] = {
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
		VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
	};
	const boolean have_stencil = (depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
	const VkPipelineDynamicStateCreateInfo dynamic = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = have_stencil ? sizeof dynamic_states / sizeof *dynamic_states : 2,
		.pDynamicStates = dynamic_states,
	};
	const VkPipelineRenderingCreateInfo rendering_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
		.pColorAttachmentFormats = &color_format, .depthAttachmentFormat = depth_format,
		.stencilAttachmentFormat = have_stencil ? depth_format : VK_FORMAT_UNDEFINED,
	};
	const VkGraphicsPipelineCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering_info,
		.stageCount = 2, .pStages = stages, .pVertexInputState = &vertex, .pInputAssemblyState = &assembly,
		.pViewportState = &view, .pRasterizationState = &raster, .pMultisampleState = &samples,
		.pDepthStencilState = &depth, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = pipeline_layout,
	};
	vk_pipeline_t *record = &pipelines[pipeline_count++];
	record->key = key;
	CHECK(CreateGraphicsPipelines(device, pipeline_cache, 1, &info, NULL, &record->pipeline));
	last_pipeline = record;
	return record->pipeline;
}

static unsigned SamplerFlags(FBITFIELD flags)
{
	const unsigned texture_flags = textures[current_texture].flags;
	unsigned sampler = 0;
	if (texture_flags & TF_WRAPX)
		sampler |= SAMPLER_REPEAT_X;
	if (texture_flags & TF_WRAPY)
		sampler |= SAMPLER_REPEAT_Y;
	if (flags & PF_ForceWrapX)
		sampler |= SAMPLER_REPEAT_X;
	if (flags & PF_ForceWrapY)
		sampler |= SAMPLER_REPEAT_Y;
	if (flags & PF_RemoveYWrap)
		sampler &= ~SAMPLER_REPEAT_Y;
	if ((texture_flags & (TF_TRANSPARENT | TF_SPRITE)) == TF_TRANSPARENT)
		return sampler;

	const boolean sprite = (texture_flags & TF_SPRITE) != 0;
	switch (sprite ? sprite_filter : texture_filter)
	{
		case HWD_SET_TEXTUREFILTER_TRILINEAR:
			sampler |= SAMPLER_MIPMAP | SAMPLER_LINEAR_MAG | SAMPLER_LINEAR_MIN;
			break;
		case HWD_SET_TEXTUREFILTER_BILINEAR:
			sampler |= SAMPLER_LINEAR_MAG | SAMPLER_LINEAR_MIN;
			break;
		case HWD_SET_TEXTUREFILTER_MIXED1:
			sampler |= SAMPLER_LINEAR_MAG;
			break;
		case HWD_SET_TEXTUREFILTER_MIXED3:
			sampler |= SAMPLER_MIPMAP | SAMPLER_LINEAR_MIN;
			break;
		case HWD_SET_TEXTUREFILTER_MIXED2:
			sampler |= SAMPLER_LINEAR_MIN;
			break;
		case HWD_SET_TEXTUREFILTER_SHARP:
			sampler |= SAMPLER_MIPMAP;
			break;
		default:
			break;
	}

	if (!sprite && (texture_flags & TF_WRAPXY) == TF_WRAPXY && max_anisotropy > 1.0f && cv_vkanisotropic.value)
	{
		sampler |= SAMPLER_MIPMAP | SAMPLER_LINEAR_MIN;
		sampler += (unsigned)cv_vkanisotropic.value * SAMPLER_FILTER_COUNT;
	}
	return sampler;
}

static void PrepareDraw(FSurfaceInfo *surface_info, FBITFIELD flags, VkPrimitiveTopology topology,
	vk_draw_kind_t kind, const vk_upload_slice_t *vertices, vk_image_t *image, unsigned sampler)
{
	if (image->mip_levels <= 1)
		sampler &= SAMPLER_MIPMAP - 1;
	else if ((sampler & SAMPLER_MIPMAP) && !image->mips_ready)
		GenerateMipmaps(image);
	const VkDescriptorSet sampler_set = GetSampler(sampler);
	BeginRendering();
	if (!color_write || (portal_enabled && portal_pass != VK_STENCIL_OP_KEEP))
		flags |= PF_Invisible;
	const vk_image_t *palette = NULL;
	if (kind != VK_DRAW_WIPE && palette_lookup.image && shaders_enabled)
	{
		if (shader_effect == VK_LIGHT_PALETTE && screen_palette.image)
			palette = &screen_palette;
		else if (shader_effect != VK_LIGHT_NONE && shader_effect != VK_LIGHT_FOG
			&& surface_info && surface_info->LightTableId
			&& surface_info->LightTableId < texture_count && textures[surface_info->LightTableId].light_table)
			palette = &textures[surface_info->LightTableId].image;
	}
	const boolean lighting = shaders_enabled && shader_effect != VK_LIGHT_NONE && kind != VK_DRAW_WIPE
		&& (surface_info || palette);
	const VkPipeline pipeline = Pipeline(flags, topology, kind, lighting, palette != NULL);
	if (bound_pipeline != pipeline)
	{
		qvkCmdBindPipeline(frame->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		bound_pipeline = pipeline;
	}
	if (portal_dirty && (depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
	{
		const VkStencilFaceFlags faces = VK_STENCIL_FACE_FRONT_AND_BACK;
		qvkCmdSetStencilTestEnable(frame->command, portal_enabled);
		qvkCmdSetStencilOp(frame->command, faces, VK_STENCIL_OP_KEEP, portal_pass, VK_STENCIL_OP_KEEP, portal_compare);
		qvkCmdSetStencilReference(frame->command, faces, portal_reference);
		qvkCmdSetStencilWriteMask(frame->command, faces, portal_pass == VK_STENCIL_OP_KEEP ? 0 : 0xff);
		portal_dirty = false;
	}
	if (bound_image != image->descriptor)
	{
		qvkCmdBindDescriptorSets(frame->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
			0, 1, &image->descriptor, 0, NULL);
		bound_image = image->descriptor;
	}
	if (bound_sampler != sampler_set)
	{
		qvkCmdBindDescriptorSets(frame->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
			1, 1, &sampler_set, 0, NULL);
		bound_sampler = sampler_set;
	}
	const UINT32 rgba = surface_info && (flags & PF_Modulated) ? surface_info->PolyColor.rgba : UINT32_MAX;
	const FBITFIELD blend = flags & PF_Blending;
	const float cutoff = (flags & PF_NoAlphaTest) || blend == PF_Fog ? -1.0f :
		!blend || blend == PF_Masked ? 0.5f : 0.0f;
	if (draw_parameters.rgba != rgba || fabsf(draw_parameters.cutoff - cutoff) > FLT_EPSILON)
	{
		draw_parameters.rgba = rgba;
		draw_parameters.cutoff = cutoff;
		draw_dirty = true;
	}
	if (palette && (bound_lookup != palette_lookup.descriptor || bound_palette != palette->descriptor))
	{
		const VkDescriptorSet sets[] = {palette_lookup.descriptor, palette->descriptor};
		qvkCmdBindDescriptorSets(frame->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 2, 2, sets, 0, NULL);
		bound_lookup = sets[0];
		bound_palette = sets[1];
	}
	if (lighting)
	{
		const UINT32 light = surface_info ? surface_info->LightInfo.light_level
			| (surface_info->LightInfo.fade_start << 8) | (surface_info->LightInfo.fade_end << 16) : 0;
		const UINT32 tint = surface_info ? surface_info->TintColor.rgba : 0;
		const UINT32 fade = surface_info ? surface_info->FadeColor.rgba : 0;
		const float time = shader_effect == VK_LIGHT_WATER ? shader_time : 0;
		if (draw_parameters.tint != tint || draw_parameters.fade != fade
			|| draw_parameters.light != light || draw_parameters.effect != (UINT32)shader_effect
			|| fabsf(draw_parameters.time - time) > FLT_EPSILON)
		{
			draw_parameters.tint = tint;
			draw_parameters.fade = fade;
			draw_parameters.light = light;
			draw_parameters.effect = shader_effect;
			draw_parameters.time = time;
			draw_dirty = true;
		}
	}
	if (matrix_dirty || draw_dirty)
	{
		qvkCmdPushConstants(frame->command, pipeline_layout, DRAW_STAGES, 0, sizeof draw_parameters, &draw_parameters);
		matrix_dirty = draw_dirty = false;
	}
	if (bound_vertices.buffer != vertices->buffer || bound_vertices.offset != vertices->offset)
	{
		qvkCmdBindVertexBuffers(frame->command, 0, 1, &vertices->buffer, &vertices->offset);
		bound_vertices = *vertices;
	}
}

static void DrawUnindexed(FSurfaceInfo *surface_info, const FOutVector *vertices, unsigned count,
	FBITFIELD flags, vk_image_t *image, unsigned sampler)
{
	const boolean lines = (flags & PF_WireFrame) != 0;
	if (count < (lines ? 2u : 3u))
		return;

	const VkPrimitiveTopology topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
	vk_upload_slice_t vertex_upload;
	const size_t bytes = count * sizeof *vertices;
	memcpy(AllocateUpload(bytes, &vertex_upload), vertices, bytes);
	PrepareDraw(surface_info, flags, topology, VK_DRAW_NORMAL, &vertex_upload, image, sampler);
	qvkCmdDraw(frame->command, count, 1, 0, 0);
}

static vk_image_t *GetTexture(FBITFIELD flags)
{
	return !current_texture || (flags & PF_NoTexture) ? WhiteTexture() : &textures[current_texture].image;
}

static void VK_DrawPolygon(FSurfaceInfo *surface_info, FOutVector *vertices, FUINT count, FBITFIELD flags)
{
	DrawUnindexed(surface_info, vertices, count, flags, GetTexture(flags), SamplerFlags(flags));
}

void VK_BatchVertices(const FOutVector *vertices, unsigned count)
{
	if (rendermode != render_vulkan)
		return;
	const size_t bytes = count * sizeof *vertices;
	memcpy(AllocateUpload(bytes, &batch_upload), vertices, bytes);
	batch_vertices = vertices;
}

static void DrawUploadedIndices(vk_upload_slice_t upload, VkIndexType type, UINT32 count)
{
	const UINT32 index_size = type == VK_INDEX_TYPE_UINT16 ? sizeof(UINT16) : sizeof(UINT32);
	const VkDeviceSize first = upload.offset / index_size;
	// Most draws share an upload page. Reuse its binding and select the slice in the draw.
	const VkDeviceSize offset = first <= UINT32_MAX - count ? 0 : upload.offset;
	if (bound_indices.buffer != upload.buffer || bound_indices.offset != offset || bound_index_type != type)
	{
		qvkCmdBindIndexBuffer(frame->command, upload.buffer, offset, type);
		bound_indices = (vk_upload_slice_t){upload.buffer, offset};
		bound_index_type = type;
	}
	qvkCmdDrawIndexed(frame->command, count, 1, offset ? 0 : (UINT32)first, 0, 0);
}

static void VK_DrawIndexed(FSurfaceInfo *surface_info, FOutVector *vertices, FUINT count,
	FBITFIELD flags, UINT32 *indices)
{
	if (count < 3)
		return;
	vk_upload_slice_t vertex_upload = batch_upload;
	if (vertices != batch_vertices)
	{
		UINT32 maximum = 0;
		for (FUINT i = 0; i < count; ++i)
			maximum = max(maximum, indices[i]);
		const size_t size = ((size_t)maximum + 1) * sizeof *vertices;
		memcpy(AllocateUpload(size, &vertex_upload), vertices, size);
	}
	vk_upload_slice_t index_upload;
	const size_t bytes = count * sizeof *indices;
	memcpy(AllocateUpload(bytes, &index_upload), indices, bytes);
	PrepareDraw(surface_info, flags, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_DRAW_NORMAL,
		&vertex_upload, GetTexture(flags), SamplerFlags(flags));
	DrawUploadedIndices(index_upload, VK_INDEX_TYPE_UINT32, count);
}

static void VK_DrawLine(F2DCoord *a, F2DCoord *b, RGBA_t color)
{
	const float angle = fabsf(b->x - a->x) > FLT_EPSILON
		? atanf((b->y - a->y) / (b->x - a->x)) : (float)(M_PI / 2.0);
	const float dx = sinf(angle) / extent.width, dy = cosf(angle) / extent.height;
	FOutVector vertices[] = {
		{a->x - dx, -(a->y + dy), 1, 0, 0}, {b->x - dx, -(b->y + dy), 1, 0, 0},
		{b->x + dx, -(b->y - dy), 1, 0, 0}, {a->x + dx, -(a->y - dy), 1, 0, 0},
	};
	FSurfaceInfo surface_info = {.PolyColor = color};
	VK_DrawPolygon(&surface_info, vertices, 4, PF_NoDepthTest | PF_NoTexture | PF_Modulated | PF_Translucent);
}

static void VK_Sky(gl_sky_t *sky)
{
	float saved[16];
	memcpy(saved, model, sizeof saved);
	Rotate(model, 270.0f, 1);
	UpdateMatrix();
	const size_t bytes = (size_t)sky->vertex_count * sizeof *sky->data;
	vk_upload_slice_t vertex_upload;
	memcpy(AllocateUpload(bytes, &vertex_upload), sky->data, bytes);
	for (unsigned textured = 0; textured <= 1; ++textured)
		for (int i = 0; i < sky->loopcount; ++i)
		{
			const gl_skyloopdef_t *loop = &sky->loops[i];
			if ((loop->use_texture != 0) != textured)
				continue;
			const VkPrimitiveTopology topology = loop->mode == HWD_SKYLOOP_FAN
				? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
			const FBITFIELD flags = PF_Translucent | PF_NoDepthTest | PF_ForceWrapY;
			PrepareDraw(NULL, flags, topology, VK_DRAW_SKY, &vertex_upload,
				textured ? GetTexture(0) : WhiteTexture(), textured ? SamplerFlags(flags) : 0);
			qvkCmdDraw(frame->command, loop->vertexcount, 1, loop->vertexindex, 0);
		}
	memcpy(model, saved, sizeof saved);
	UpdateMatrix();
}

static const FOutVector screen_quad[] = {
	{-1, 1, 0, 0, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}, {1, 1, 0, 1, 0},
};

static void VK_DrawScreen(int texture, FSurfaceInfo *surface_info, FBITFIELD flags, FBOOLEAN clear)
{
	if ((unsigned)texture >= SCREEN_TEXTURES || !screen_images[texture].image)
		return;
	if (clear)
		VK_ClearBuffer(true, true, NULL);
	Identity(draw_parameters.matrix);
	matrix_dirty = true;
	DrawUnindexed(surface_info, screen_quad, 4, flags | PF_NoDepthTest | PF_NoAlphaTest,
		&screen_images[texture], 0);
	UpdateMatrix();
}

static void VK_DrawFinal(int texture, int x, int y, int width, int height)
{
	(void)x; (void)y; (void)width; (void)height;
	VK_DrawScreen(texture, NULL, 0, false);
}

static void VK_Wipe(int start, int end, FSurfaceInfo *surface_info, FBITFIELD flags)
{
	if ((unsigned)end >= SCREEN_TEXTURES || !screen_images[end].image)
		return;
	if ((unsigned)start >= SCREEN_TEXTURES || !screen_images[start].image || !current_texture)
	{
		VK_DrawScreen(end, NULL, 0, true);
		return;
	}

	vk_upload_slice_t vertex_upload;
	memcpy(AllocateUpload(sizeof screen_quad, &vertex_upload), screen_quad, sizeof screen_quad);
	const VkViewport saved_viewport = viewport;
	viewport = (VkViewport){0, 0, (float)extent.width, (float)extent.height, 0, 1};
	Identity(draw_parameters.matrix);
	matrix_dirty = true;
	draw_parameters.wipe_mode = VK_WIPE_BLEND;
	if (surface_info)
		draw_parameters.wipe_mode = (flags & PF_Additive) ? VK_WIPE_BRIGHTEN : VK_WIPE_DARKEN;

	PrepareDraw(surface_info, PF_NoDepthTest | PF_NoAlphaTest | (surface_info ? PF_Modulated : 0),
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_DRAW_WIPE, &vertex_upload, &screen_images[start], 0);
	ApplyViewport();
	const VkDescriptorSet images[] = {screen_images[end].descriptor, textures[current_texture].image.descriptor};
	qvkCmdBindDescriptorSets(frame->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
		2, 2, images, 0, NULL);
	bound_lookup = bound_palette = VK_NULL_HANDLE;
	qvkCmdDraw(frame->command, 4, 1, 0, 0);
	viewport = saved_viewport;
	ApplyViewport();
	UpdateMatrix();
}

static void SetPortalStencil(INT32 value)
{
	if (!(depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT))
		return;

	portal_enabled = value != 0;
	portal_dirty = true;
	portal_reference = 0;
	portal_compare = VK_COMPARE_OP_EQUAL;
	portal_pass = VK_STENCIL_OP_KEEP;
	if (value >= 2000 || (value >= 100 && value < 200))
	{
		portal_reference = value >= 2000 ? value - 2000 : value - 100;
		portal_pass = VK_STENCIL_OP_INCREMENT_AND_CLAMP;
	}
	else if (value == 1 || value >= 1000)
	{
		portal_reference = value == 1 ? 1 : value - 1000;
		portal_compare = VK_COMPARE_OP_ALWAYS;
		portal_pass = VK_STENCIL_OP_REPLACE;
	}
	else if (value >= 200)
		portal_reference = value - 200;
	else if (value == 2)
		portal_reference = 1;
	else if (value == 4)
		portal_compare = VK_COMPARE_OP_NOT_EQUAL;
	if (value == 1)
	{
		BeginRendering();
		const VkClearAttachment clear = {.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT, .clearValue.depthStencil = {1, 0}};
		const VkClearRect rect = {.rect = {{0, 0}, extent}, .layerCount = 1};
		qvkCmdClearAttachments(frame->command, 1, &clear, 1, &rect);
	}
}

static void VK_Special(hwdspecialstate_t state, INT32 value)
{
	switch (state)
	{
		case HWD_SET_SHADERS:
			shaders_enabled = value != 0;
			shader_effect = VK_LIGHT_NONE;
			break;
		case HWD_SET_MODEL_LIGHTING:
			model_lighting = value != 0;
			break;
		case HWD_SET_TEXTUREFILTERMODE:
			texture_filter = value;
			break;
		case HWD_SET_SPRITEFILTERMODE:
			sprite_filter = value;
			break;
		case HWD_SET_PORTALSTENCIL:
			SetPortalStencil(value);
			break;
		case HWD_SET_COLORWRITE:
			color_write = value != 0;
			break;
		default:
			break;
	}
}

static void VK_FlushScreen(void)
{
	if (!device)
		return;
	// Current commands can still reference the old screens. Resize releases them after the queue drains.
	if (active_frame)
		return;
	CHECK(DeviceWaitIdle(device));
	for (unsigned i = 0; i < SCREEN_TEXTURES; ++i)
		DestroyImage(&screen_images[i]);
}

static UINT32 VK_TextureBytes(void)
{
	UINT64 total = 0;
	for (unsigned i = 1; i < texture_count; ++i)
		if (textures[i].owner)
			total += textures[i].image.allocation_size;
	return total > UINT32_MAX ? UINT32_MAX : (UINT32)total;
}

