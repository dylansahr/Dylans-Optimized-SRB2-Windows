// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 1998-2000 by DooM Legacy Team.
// Copyright (C) 1999-2024 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file hw_md2.c
/// \brief 3D Model Handling
///	Inspired from md2.c by Mete Ciragan (mete@swissquake.ch)

#ifdef __GNUC__
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../d_main.h"
#include "../doomdef.h"
#include "../doomstat.h"
#include "../i_system.h"
#include "../fastcmp.h"

#ifdef HWRENDER
#include "hw_drv.h"
#include "hw_light.h"
#include "hw_md2.h"
#include "hw_glob.h"
#include "../d_main.h"
#include "../r_bsp.h"
#include "../r_fps.h"
#include "../r_main.h"
#include "../m_misc.h"
#include "../w_wad.h"
#include "../z_zone.h"
#include "../r_state.h"
#include "../r_things.h"
#include "../r_draw.h"
#include "../r_picformats.h"
#include "../p_tick.h"
#include "hw_model.h"
#include "hw_md3load.h"

#include "hw_main.h"
#include "../v_video.h"
#ifdef HAVE_PNG

#ifndef _MSC_VER
#ifndef _LARGEFILE64_SOURCE
#define _LARGEFILE64_SOURCE
#endif
#endif

#ifndef _LFS64_LARGEFILE
#define _LFS64_LARGEFILE
#endif

#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 0
#endif

 #include "png.h"
 #ifndef PNG_READ_SUPPORTED
 #undef HAVE_PNG
 #endif
 #if PNG_LIBPNG_VER < 100207
 //#undef HAVE_PNG
 #endif
#endif

#ifndef errno
#include "errno.h"
#endif

md2_t md2_models[NUMSPRITES];
md2_t *md2_playermodels = NULL;
size_t md2_numplayermodels = 0;


/*
 * free model
 */
#if 0
static void md2_freeModel (model_t *model)
{
	UnloadModel(model);
}
#endif


//
// load model
//
// Hurdler: the current path is the Legacy.exe path
static model_t *md2_readModel(const char *filename)
{
	//Filename checking fixed ~Monster Iestyn and Golden
	if (FIL_FileExists(va("%s"PATHSEP"%s", srb2home, filename)))
		return LoadModel(va("%s"PATHSEP"%s", srb2home, filename), PU_STATIC);

	if (FIL_FileExists(va("%s"PATHSEP"%s", srb2path, filename)))
		return LoadModel(va("%s"PATHSEP"%s", srb2path, filename), PU_STATIC);

	return NULL;
}

static inline void md2_printModelInfo (model_t *model)
{
#if 0
	INT32 i;

	CONS_Debug(DBG_RENDER, "magic:\t\t\t%c%c%c%c\n", model->header.magic>>24,
	            (model->header.magic>>16)&0xff,
	            (model->header.magic>>8)&0xff,
	             model->header.magic&0xff);
	CONS_Debug(DBG_RENDER, "version:\t\t%d\n", model->header.version);
	CONS_Debug(DBG_RENDER, "skinWidth:\t\t%d\n", model->header.skinWidth);
	CONS_Debug(DBG_RENDER, "skinHeight:\t\t%d\n", model->header.skinHeight);
	CONS_Debug(DBG_RENDER, "frameSize:\t\t%d\n", model->header.frameSize);
	CONS_Debug(DBG_RENDER, "numSkins:\t\t%d\n", model->header.numSkins);
	CONS_Debug(DBG_RENDER, "numVertices:\t\t%d\n", model->header.numVertices);
	CONS_Debug(DBG_RENDER, "numTexCoords:\t\t%d\n", model->header.numTexCoords);
	CONS_Debug(DBG_RENDER, "numTriangles:\t\t%d\n", model->header.numTriangles);
	CONS_Debug(DBG_RENDER, "numGlCommands:\t\t%d\n", model->header.numGlCommands);
	CONS_Debug(DBG_RENDER, "numFrames:\t\t%d\n", model->header.numFrames);
	CONS_Debug(DBG_RENDER, "offsetSkins:\t\t%d\n", model->header.offsetSkins);
	CONS_Debug(DBG_RENDER, "offsetTexCoords:\t%d\n", model->header.offsetTexCoords);
	CONS_Debug(DBG_RENDER, "offsetTriangles:\t%d\n", model->header.offsetTriangles);
	CONS_Debug(DBG_RENDER, "offsetFrames:\t\t%d\n", model->header.offsetFrames);
	CONS_Debug(DBG_RENDER, "offsetGlCommands:\t%d\n", model->header.offsetGlCommands);
	CONS_Debug(DBG_RENDER, "offsetEnd:\t\t%d\n", model->header.offsetEnd);

	for (i = 0; i < model->header.numFrames; i++)
		CONS_Debug(DBG_RENDER, "%s ", model->frames[i].name);
	CONS_Debug(DBG_RENDER, "\n");
#else
	(void)model;
#endif
}

static UINT8 *R_ReadArchiveModelImage(UINT16 wad, const char *name, const char *extension, size_t *size);
static UINT16 R_FindModelLump(UINT16 wad, const char *name);
static UINT16 R_FindModelImageLump(UINT16 wad, const char *name, const char *extension);

#ifdef HAVE_PNG
#ifndef NO_PNG_LUMPS
static GLTextureFormat_t R_DecodeArchiveModelPNG(UINT16 wad, const char *name,
	UINT8 *png, size_t size, int *w, int *h, void **data, INT32 tag)
{
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
	decoded_png_t image;
	const UINT16 lump = R_FindModelImageLump(wad, name, ".png");
	if (lump != INT16_MAX && W_TakePrecachedPNG(((lumpnum_t)wad << 16) | lump, &image))
	{
		*w = image.width;
		*h = image.height;
		*data = Picture_ConvertDecodedPNG(&image, PICFMT_FLAT32, NULL, 0, NULL);
	}
	else
#else
	(void)wad;
	(void)name;
#endif
		*data = Picture_PNGConvert(png, PICFMT_FLAT32, w, h, NULL, NULL, size, NULL, 0);
	if (!*data)
		return 0;
	Z_SetUser(*data, data);
	Z_ChangeTag(*data, tag);
	return GL_TEXFMT_RGBA;
}
#endif

static void PNG_error(png_structp PNG, png_const_charp pngtext)
{
	CONS_Debug(DBG_RENDER, "libpng error at %p: %s", PNG, pngtext);
	//I_Error("libpng error at %p: %s", PNG, pngtext);
}

static void PNG_warn(png_structp PNG, png_const_charp pngtext)
{
	CONS_Debug(DBG_RENDER, "libpng warning at %p: %s", PNG, pngtext);
}

static GLTextureFormat_t PNG_Load(UINT16 wad, const char *filename, int *w, int *h, void **data, INT32 tag)
{
#ifndef NO_PNG_LUMPS
	if (wad != UINT16_MAX)
	{
		size_t size;
		UINT8 *png = R_ReadArchiveModelImage(wad, filename, ".png", &size);
		if (!png)
			return 0;
		const GLTextureFormat_t format = R_DecodeArchiveModelPNG(wad, filename, png, size, w, h, data, tag);
		free(png);
		return format;
	}
#else
	if (wad != UINT16_MAX)
		return 0;
#endif

	png_structp png_ptr;
	png_infop png_info_ptr;
	png_uint_32 width, height;
	int bit_depth, color_type;
#ifdef PNG_SETJMP_SUPPORTED
#ifdef USE_FAR_KEYWORD
	jmp_buf jmpbuf;
#endif
#endif
	volatile png_FILE_p png_FILE;
	//Filename checking fixed ~Monster Iestyn and Golden
	char *pngfilename = va("%s"PATHSEP"models"PATHSEP"%s", srb2home, filename);

	FIL_ForceExtension(pngfilename, ".png");
	png_FILE = fopen(pngfilename, "rb");
	if (!png_FILE)
	{
		pngfilename = va("%s"PATHSEP"models"PATHSEP"%s", srb2path, filename);
		FIL_ForceExtension(pngfilename, ".png");
		png_FILE = fopen(pngfilename, "rb");
		//CONS_Debug(DBG_RENDER, "M_SavePNG: Error on opening %s for loading\n", filename);
		if (!png_FILE)
			return 0;
	}

	png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL,
		PNG_error, PNG_warn);
	if (!png_ptr)
	{
		CONS_Debug(DBG_RENDER, "PNG_Load: Error on initialize libpng\n");
		fclose(png_FILE);
		return 0;
	}

	png_info_ptr = png_create_info_struct(png_ptr);
	if (!png_info_ptr)
	{
		CONS_Debug(DBG_RENDER, "PNG_Load: Error on allocate for libpng\n");
		png_destroy_read_struct(&png_ptr, NULL, NULL);
		fclose(png_FILE);
		return 0;
	}

#ifdef USE_FAR_KEYWORD
	if (setjmp(jmpbuf))
#else
	if (setjmp(png_jmpbuf(png_ptr)))
#endif
	{
		//CONS_Debug(DBG_RENDER, "libpng load error on %s\n", filename);
		png_destroy_read_struct(&png_ptr, &png_info_ptr, NULL);
		fclose(png_FILE);
		Z_Free(*data);
		return 0;
	}
#ifdef USE_FAR_KEYWORD
	png_memcpy(png_jmpbuf(png_ptr), jmpbuf, sizeof jmp_buf);
#endif

	png_init_io(png_ptr, png_FILE);

#ifdef PNG_SET_USER_LIMITS_SUPPORTED
	png_set_user_limits(png_ptr, MAX_PNG_DIMENSIONS, MAX_PNG_DIMENSIONS);
#endif

	png_read_info(png_ptr, png_info_ptr);

	png_get_IHDR(png_ptr, png_info_ptr, &width, &height, &bit_depth, &color_type,
	 NULL, NULL, NULL);
	if (!width || !height
	|| width > MAX_PNG_DIMENSIONS || height > MAX_PNG_DIMENSIONS
	|| (UINT64)width * (UINT64)height > (UINT64)MAX_PNG_PIXELS)
		png_error(png_ptr, "image dimensions exceed SRB2's safe PNG limits");

	if (bit_depth == 16)
		png_set_strip_16(png_ptr);

	if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
		png_set_gray_to_rgb(png_ptr);
	else if (color_type == PNG_COLOR_TYPE_PALETTE)
		png_set_palette_to_rgb(png_ptr);

	if (png_get_valid(png_ptr, png_info_ptr, PNG_INFO_tRNS))
		png_set_tRNS_to_alpha(png_ptr);
	else if (color_type != PNG_COLOR_TYPE_RGB_ALPHA && color_type != PNG_COLOR_TYPE_GRAY_ALPHA)
	{
#if PNG_LIBPNG_VER < 10207
		png_set_filler(png_ptr, 0xFF, PNG_FILLER_AFTER);
#else
		png_set_add_alpha(png_ptr, 0xFF, PNG_FILLER_AFTER);
#endif
	}

	png_read_update_info(png_ptr, png_info_ptr);

	{
		png_uint_32 i, pitch = png_get_rowbytes(png_ptr, png_info_ptr);
		png_bytep PNG_image = Z_Malloc(pitch*height, tag, data);
		png_bytepp row_pointers = png_malloc(png_ptr, height * sizeof (png_bytep));
		for (i = 0; i < height; i++)
			row_pointers[i] = PNG_image + i*pitch;
		png_read_image(png_ptr, row_pointers);
		png_free(png_ptr, (png_voidp)row_pointers);
	}

	png_destroy_read_struct(&png_ptr, &png_info_ptr, NULL);

	fclose(png_FILE);
	*w = (int)width;
	*h = (int)height;
	return GL_TEXFMT_RGBA;
}
#endif

typedef struct
{
	UINT8 manufacturer;
	UINT8 version;
	UINT8 encoding;
	UINT8 bitsPerPixel;
	INT16 xmin;
	INT16 ymin;
	INT16 xmax;
	INT16 ymax;
	INT16 hDpi;
	INT16 vDpi;
	UINT8 colorMap[48];
	UINT8 reserved;
	UINT8 numPlanes;
	INT16 bytesPerLine;
	INT16 paletteInfo;
	INT16 hScreenSize;
	INT16 vScreenSize;
	UINT8 filler[54];
} PcxHeader;

static GLTextureFormat_t R_LoadArchivePCX(UINT16 wad, const char *filename, int *w, int *h, void **data, INT32 tag)
{
	size_t bytes;
	UINT8 *file = R_ReadArchiveModelImage(wad, filename, ".pcx", &bytes);
	if (!file)
		return 0;

	GLTextureFormat_t format = 0;
	PcxHeader header;
	if (bytes <= sizeof header + 768)
		goto done;

	memcpy(&header, file, sizeof header);
	*w = header.xmax - header.xmin + 1;
	*h = header.ymax - header.ymin + 1;
	if (header.bitsPerPixel != 8 || *w <= 0 || *h <= 0 || *w > MAX_PNG_DIMENSIONS
		|| *h > MAX_PNG_DIMENSIONS || (UINT64)*w * *h > MAX_PNG_PIXELS)
		goto done;

	const UINT8 *palette = file + bytes - 768;
	const UINT8 *read = file + sizeof header;
	const size_t count = (size_t)*w * *h;
	RGBA_t *image = Z_Malloc(count * sizeof *image, tag, data);
	size_t out = 0;
	while (out < count && read < palette)
	{
		UINT8 index = *read++;
		size_t reps = 1;
		if (index >= 192)
		{
			reps = index - 192;
			if (read >= palette || !reps || reps > count - out)
				break;
			index = *read++;
		}
		const UINT8 *rgb = palette + index * 3;
		const RGBA_t color = { .s = {rgb[0], rgb[1], rgb[2], 255} };
		while (reps--)
			image[out++] = color;
	}
	if (out == count)
		format = GL_TEXFMT_RGBA;
	else
		Z_Free(image);
done:
	free(file);
	return format;
}

static GLTextureFormat_t PCX_Load(UINT16 wad, const char *filename, int *w, int *h, void **data, INT32 tag)
{
	if (wad != UINT16_MAX)
		return R_LoadArchivePCX(wad, filename, w, h, data, tag);

	PcxHeader header;
#define PALSIZE 768
	UINT8 palette[PALSIZE];
	const UINT8 *pal;
	RGBA_t *image;
	size_t pw, ph, size, ptr = 0;
	INT32 ch, rep;
	FILE *file;
	//Filename checking fixed ~Monster Iestyn and Golden
	char *pcxfilename = va("%s"PATHSEP"models"PATHSEP"%s", srb2home, filename);

	FIL_ForceExtension(pcxfilename, ".pcx");
	file = fopen(pcxfilename, "rb");
	if (!file)
	{
		pcxfilename = va("%s"PATHSEP"models"PATHSEP"%s", srb2path, filename);
		FIL_ForceExtension(pcxfilename, ".pcx");
		file = fopen(pcxfilename, "rb");
		if (!file)
			return 0;
	}

	if (fread(&header, sizeof (PcxHeader), 1, file) != 1)
	{
		fclose(file);
		return 0;
	}

	*w = header.xmax - header.xmin + 1;
	*h = header.ymax - header.ymin + 1;
	if (header.bitsPerPixel != 8 || *w <= 0 || *h <= 0
		|| *w > MAX_PNG_DIMENSIONS || *h > MAX_PNG_DIMENSIONS
		|| (UINT64)*w * (UINT64)*h > MAX_PNG_PIXELS
		|| fseek(file, -PALSIZE, SEEK_END) != 0)
	{
		fclose(file);
		return 0;
	}

	pw = (size_t)*w;
	ph = (size_t)*h;
	image = Z_Malloc(pw * ph * sizeof *image, tag, data);

	if (fread(palette, sizeof (UINT8), PALSIZE, file) != PALSIZE)
	{
		Z_Free(image);
		fclose(file);
		return 0;
	}
	fseek(file, sizeof (PcxHeader), SEEK_SET);

	size = pw * ph;
	while (ptr < size)
	{
		ch = fgetc(file);  //Hurdler: beurk
		if (ch >= 192)
		{
			rep = ch - 192;
			ch = fgetc(file);
		}
		else
		{
			rep = 1;
		}
		if (ch == EOF || rep <= 0 || (size_t)rep > size - ptr)
		{
			Z_Free(image);
			fclose(file);
			return 0;
		}

		while (rep--)
		{
			pal = palette + ch*3;
			image[ptr].s.red   = *pal++;
			image[ptr].s.green = *pal++;
			image[ptr].s.blue  = *pal++;
			image[ptr].s.alpha = 0xFF;
			ptr++;
		}
	}
	fclose(file);
	return GL_TEXFMT_RGBA;
}

// -----------------+
// md2_loadTexture  : Download a pcx or png texture for models
// -----------------+
typedef struct shared_model_texture_s
{
	struct shared_model_texture_s *next;
	patch_t *patch;
	struct software_model_image_s *software_image;
	UINT8 *png;
	size_t size;
	UINT16 wad;
	UINT32 references;
} shared_model_texture_t;

static shared_model_texture_t *shared_model_textures;
static void R_FreeSoftwareModelImage(struct software_model_image_s *image);

static void md2_releaseTexture(md2_t *model)
{
	shared_model_texture_t *shared = model->shared_texture;
	if (model->grpatch && (!shared || model->grpatch != shared->patch))
		Patch_Free(model->grpatch);
	if (shared && --shared->references == 0)
	{
		shared_model_texture_t **link = &shared_model_textures;
		while (*link != shared)
			link = &(*link)->next;
		*link = shared->next;
		if (shared->patch)
			Patch_Free(shared->patch);
		R_FreeSoftwareModelImage(shared->software_image);
		free(shared->png);
		free(shared);
	}
}

#if defined(HAVE_PNG) && !defined(NO_PNG_LUMPS)
static void R_ShareModelPNG(md2_t *model, boolean create)
{
	if (model->shared_texture)
	{
		if (!model->grpatch)
			model->grpatch = model->shared_texture->patch;
		if (!model->software_image)
			model->software_image = model->shared_texture->software_image;
		return;
	}
	if (model->wad == UINT16_MAX || (!create && !shared_model_textures))
		return;

	const UINT16 lump = R_FindModelImageLump(model->wad, model->filename, ".png");
	if (lump == INT16_MAX)
		return;
	const size_t size = W_LumpLengthPwad(model->wad, lump);
	shared_model_texture_t *match = shared_model_textures;
	while (match && (match->wad != model->wad || match->size != size))
		match = match->next;
	if (!match && !create)
		return;

	// The base patch and Software palette cache depend on the blend mask.
	char mask[MODEL_PATH_SIZE + 16];
	strlcpy(mask, model->filename, sizeof mask);
	FIL_ForceExtension(mask, "_blend.png");
	if (R_FindModelLump(model->wad, mask) != INT16_MAX)
		return;
	FIL_ForceExtension(mask, ".pcx");
	if (R_FindModelLump(model->wad, mask) != INT16_MAX)
		return;

	size_t bytes;
	UINT8 *png = R_ReadArchiveModelImage(model->wad, model->filename, ".png", &bytes);
	if (!png)
		return;
	while (match)
	{
		if (match->wad == model->wad && match->size == bytes && !memcmp(match->png, png, bytes))
		{
			++match->references;
			model->shared_texture = match;
			if (!model->grpatch)
				model->grpatch = match->patch;
			if (!model->software_image)
				model->software_image = match->software_image;
			model->noblendfile = true;
			free(png);
			return;
		}
		match = match->next;
	}
	if (create)
	{
		shared_model_texture_t *shared = malloc(sizeof *shared);
		if (shared)
		{
			*shared = (shared_model_texture_t){.next = shared_model_textures, .png = png,
				.size = bytes, .wad = model->wad, .references = 1};
			shared_model_textures = model->shared_texture = shared;
			model->noblendfile = true;
			return;
		}
	}
	free(png);
}
#endif

static void md2_loadTexture(md2_t *model)
{
	const char *filename = model->filename;
#if defined(HAVE_PNG) && !defined(NO_PNG_LUMPS)
	R_ShareModelPNG(model, true);
#endif
	patch_t *patch = model->grpatch;
	if (!patch)
		model->grpatch = patch = Patch_Create(0, 0);
	GLPatch_t *grPatch = Patch_AllocateHardwarePatch(patch);
	if (grPatch->mipmap->data && !model->shared_texture)
		Z_Free(grPatch->mipmap->data);

	if (!HWR_TextureHandle(grPatch->mipmap) && !grPatch->mipmap->data)
	{
		int w = 0, h = 0;

#ifdef HAVE_PNG
#ifndef NO_PNG_LUMPS
		if (model->shared_texture)
		{
			shared_model_texture_t *shared = model->shared_texture;
			grPatch->mipmap->format = R_DecodeArchiveModelPNG(model->wad, filename,
				shared->png, shared->size, &w, &h,
				&grPatch->mipmap->data, PU_HWRMODELTEXTURE);
			if (grPatch->mipmap->format)
				shared->patch = patch;
		}
		else
#endif
			grPatch->mipmap->format = PNG_Load(model->wad, filename, &w, &h, &grPatch->mipmap->data, PU_HWRMODELTEXTURE);
		if (grPatch->mipmap->format == 0)
#endif
		grPatch->mipmap->format = PCX_Load(model->wad, filename, &w, &h, &grPatch->mipmap->data, PU_HWRMODELTEXTURE);
		if (grPatch->mipmap->format == 0)
		{
			model->notexturefile = true; // mark it so its not searched for again repeatedly
			return;
		}

		HWR_DeleteTextureCopies(grPatch->mipmap);
		grPatch->mipmap->flags = 0;

		patch->width = (INT16)w;
		patch->height = (INT16)h;
		grPatch->mipmap->width = (UINT16)w;
		grPatch->mipmap->height = (UINT16)h;

		// for palette rendering, color cube is applied in post-processing instead of here
		if (!HWR_ShouldUsePaletteRendering())
			V_CubeApplyPixels(grPatch->mipmap->data, (size_t)w * h);
	}
	HWD.pfnSetTexture(grPatch->mipmap);
}

// -----------------+
// md2_loadBlendTexture  : Download a pcx or png texture for blending MD2 models
// -----------------+
static void md2_loadBlendTexture(md2_t *model)
{
	patch_t *patch;
	GLPatch_t *grPatch;
	char *filename = Z_Malloc(strlen(model->filename)+7, PU_STATIC, NULL);

	strcpy(filename, model->filename);
	FIL_ForceExtension(filename, "_blend.png");

	if (model->blendgrpatch)
		patch = model->blendgrpatch;
	else
		model->blendgrpatch = patch = Patch_Create(0, 0);

	grPatch = (GLPatch_t *)Patch_AllocateHardwarePatch(patch);
	if (grPatch->mipmap->data)
		Z_Free(grPatch->mipmap->data);

	grPatch = (GLPatch_t *)Patch_AllocateHardwarePatch(patch);

	if (!HWR_TextureHandle(grPatch->mipmap) && !grPatch->mipmap->data)
	{
		int w = 0, h = 0;
#ifdef HAVE_PNG
		grPatch->mipmap->format = PNG_Load(model->wad, filename, &w, &h, &grPatch->mipmap->data, PU_HWRMODELTEXTURE);
		if (grPatch->mipmap->format == 0)
#endif
		grPatch->mipmap->format = PCX_Load(model->wad, filename, &w, &h, &grPatch->mipmap->data, PU_HWRMODELTEXTURE);
		if (grPatch->mipmap->format == 0)
		{
			model->noblendfile = true; // mark it so its not searched for again repeatedly
			Z_Free(filename);
			return;
		}

		HWR_DeleteTextureCopies(grPatch->mipmap);
		grPatch->mipmap->flags = 0;

		patch->width = (INT16)w;
		patch->height = (INT16)h;
		grPatch->mipmap->width = (UINT16)w;
		grPatch->mipmap->height = (UINT16)h;
	}
	HWD.pfnSetTexture(grPatch->mipmap); // We do need to do this so that it can be cleared and knows to recreate it when necessary

	Z_Free(filename);
}

#include "hw_modeldefs.inc"
#ifdef HAVE_SDL
#include "SDL3/SDL.h"
#include "model7z.h"
#include "hw_modelimport.inc"
#endif

md2_t *HWR_ModelForMobj(const mobj_t *mobj)
{
	md2_t *model;

	if (!mobj)
		return NULL;

	if (mobj->skin && mobj->sprite == SPR_PLAY)
	{
		const size_t skin = ((const skin_t *)mobj->skin)->skinnum;
		if (skin >= md2_numplayermodels)
			return NULL;
		model = &md2_playermodels[skin];
	}
	else
	{
		if ((unsigned)mobj->sprite >= NUMSPRITES)
			return NULL;
		model = &md2_models[mobj->sprite];
	}

	return model->found && model->scale >= 0.0f ? model : NULL;
}

// Define for getting accurate color brightness readings according to how the human eye sees them.
// https://en.wikipedia.org/wiki/Relative_luminance
// 0.2126 to red
// 0.7152 to green
// 0.0722 to blue
#define SETBRIGHTNESS(brightness,r,g,b) \
	brightness = (UINT8)(((1063*(UINT16)(r))/5000) + ((3576*(UINT16)(g))/5000) + ((361*(UINT16)(b))/5000))

#define MODEL_PALETTE_COLOR(index) (palette[(index) & 0xFF])
static void R_BlendModelPixels(const RGBA_t *image, const RGBA_t *blendimage, RGBA_t *cur,
	UINT32 size, INT32 skinnum, skincolornum_t color, const RGBA_t *palette)
{
	RGBA_t blendcolor = palette[0];
	UINT16 translation[16] = {0};
	UINT8 cutoff[16] = {0};
	UINT8 translen = 0;
	UINT8 i;

	// TC_METALSONIC includes an actual skincolor translation, on top of its flashing.
	if (skinnum == TC_METALSONIC)
		color = SKINCOLOR_COBALT;

	if (color != SKINCOLOR_NONE && color < numskincolors)
	{
		UINT8 numdupes = 1;

		translation[translen] = skincolors[color].ramp[0];
		cutoff[translen] = 255;

		for (i = 1; i < 16; i++)
		{
			if (translation[translen] == skincolors[color].ramp[i])
			{
				numdupes++;
				continue;
			}

			if (translen > 0)
			{
				cutoff[translen] = cutoff[translen-1] - (256 / (16 / numdupes));
			}

			numdupes = 1;
			translen++;

			translation[translen] = (UINT16)skincolors[color].ramp[i];
		}

		translen++;
	}

	while (size--)
	{
		if (skinnum == TC_ALLWHITE)
		{
			// Turn everything white
			cur->s.red = cur->s.green = cur->s.blue = 255;
			cur->s.alpha = image->s.alpha;
		}
		else
		{
			// Everything below requires a blend image
			if (blendimage == NULL)
			{
				cur->rgba = image->rgba;
				goto skippixel;
			}

			// Metal Sonic dash mode
			if (skinnum == TC_DASHMODE)
			{
				if (image->s.alpha == 0 && blendimage->s.alpha == 0)
				{
					// Don't bother with blending the pixel if the alpha of the blend pixel is 0
					cur->rgba = image->rgba;
				}
				else
				{
					UINT8 ialpha = 255 - blendimage->s.alpha, balpha = blendimage->s.alpha;
					RGBA_t icolor = *image, bcolor;

					memset(&bcolor, 0x00, sizeof(RGBA_t));

					if (blendimage->s.alpha)
					{
						bcolor.s.blue = 0;
						bcolor.s.red = 255;
						bcolor.s.green = (blendimage->s.red + blendimage->s.green + blendimage->s.blue) / 3;
					}

					if (image->s.alpha && image->s.red > image->s.green << 1) // this is pretty arbitrary, but it works well for Metal Sonic
					{
						icolor.s.red = image->s.blue;
						icolor.s.blue = image->s.red;
					}

					cur->s.red = (ialpha * icolor.s.red + balpha * bcolor.s.red)/255;
					cur->s.green = (ialpha * icolor.s.green + balpha * bcolor.s.green)/255;
					cur->s.blue = (ialpha * icolor.s.blue + balpha * bcolor.s.blue)/255;
					cur->s.alpha = image->s.alpha;
				}
			}
			else
			{
				// All settings that use skincolors!
				UINT16 brightness;

				if (translen <= 0)
				{
					cur->rgba = image->rgba;
					goto skippixel;
				}

				// Don't bother with blending the pixel if the alpha of the blend pixel is 0
				if (skinnum == TC_RAINBOW)
				{
					if (image->s.alpha == 0 && blendimage->s.alpha == 0)
					{
						cur->rgba = image->rgba;
						goto skippixel;
					}
					else
					{
						UINT16 imagebright, blendbright;
						SETBRIGHTNESS(imagebright,image->s.red,image->s.green,image->s.blue);
						SETBRIGHTNESS(blendbright,blendimage->s.red,blendimage->s.green,blendimage->s.blue);
						// slightly dumb average between the blend image color and base image colour, usually one or the other will be fully opaque anyway
						brightness = (imagebright*(255-blendimage->s.alpha))/255 + (blendbright*blendimage->s.alpha)/255;
					}
				}
				else
				{
					if (blendimage->s.alpha == 0)
					{
						cur->rgba = image->rgba;
						goto skippixel; // for metal sonic blend
					}
					else
					{
						SETBRIGHTNESS(brightness,blendimage->s.red,blendimage->s.green,blendimage->s.blue);
					}
				}

				// Calculate a sort of "gradient" for the skincolor
				// (Me splitting this into a function didn't work, so I had to ruin this entire function's groove...)
				{
					RGBA_t nextcolor;
					UINT8 firsti, secondi, mul, mulmax;
					INT32 r, g, b;

					// Rainbow needs to find the closest match to the textures themselves, instead of matching brightnesses to other colors.
					// Ensue horrible mess.
					if (skinnum == TC_RAINBOW)
					{
						UINT16 brightdif = 256;
						UINT8 colorbrightnesses[16];
						INT32 compare, m, d;

						// Ignore pure white & pitch black
						if (brightness > 253 || brightness < 2)
						{
							cur->rgba = image->rgba;
							cur++; image++; blendimage++;
							continue;
						}

						firsti = 0;
						mul = 0;
						mulmax = 1;

						for (i = 0; i < translen; i++)
						{
							RGBA_t tempc = MODEL_PALETTE_COLOR(translation[i]);
							SETBRIGHTNESS(colorbrightnesses[i], tempc.s.red, tempc.s.green, tempc.s.blue); // store brightnesses for comparison
						}

						for (i = 0; i < translen; i++)
						{
							if (brightness > colorbrightnesses[i]) // don't allow greater matches (because calculating a makeshift gradient for this is already a huge mess as is)
								continue;

							compare = abs((INT16)(colorbrightnesses[i]) - (INT16)(brightness));

							if (compare < brightdif)
							{
								brightdif = (UINT16)compare;
								firsti = i; // best matching color that's equal brightness or darker
							}
						}

						secondi = firsti+1; // next color in line
						if (secondi >= translen)
						{
							m = (INT16)brightness; // - 0;
							d = (INT16)colorbrightnesses[firsti]; // - 0;
						}
						else
						{
							m = (INT16)brightness - (INT16)colorbrightnesses[secondi];
							d = (INT16)colorbrightnesses[firsti] - (INT16)colorbrightnesses[secondi];
						}

						if (m >= d)
							m = d-1;

						mulmax = 16;

						// calculate the "gradient" multiplier based on how close this color is to the one next in line
						if (m <= 0 || d <= 0)
							mul = 0;
						else
							mul = (mulmax-1) - ((m * mulmax) / d);
					}
					else
					{
						// Just convert brightness to a skincolor value, use distance to next position to find the gradient multipler
						firsti = 0;

						for (i = 1; i < translen; i++)
						{
							if (brightness >= cutoff[i])
								break;
							firsti = i;
						}

						secondi = firsti+1;

						mulmax = cutoff[firsti];
						if (secondi < translen)
							mulmax -= cutoff[secondi];

						mul = cutoff[firsti] - brightness;
					}

					blendcolor = MODEL_PALETTE_COLOR(translation[firsti]);

					if (secondi >= translen)
						mul = 0;

					if (mul > 0) // If it's 0, then we only need the first color.
					{
#if 0
						if (secondi >= translen)
						{
							// blend to black
							nextcolor = MODEL_PALETTE_COLOR(31);
						}
						else
#endif
							nextcolor = MODEL_PALETTE_COLOR(translation[secondi]);

						// Find difference between points
						r = (INT32)(nextcolor.s.red - blendcolor.s.red);
						g = (INT32)(nextcolor.s.green - blendcolor.s.green);
						b = (INT32)(nextcolor.s.blue - blendcolor.s.blue);

						// Find the gradient of the two points
						r = ((mul * r) / mulmax);
						g = ((mul * g) / mulmax);
						b = ((mul * b) / mulmax);

						// Add gradient value to color
						blendcolor.s.red += r;
						blendcolor.s.green += g;
						blendcolor.s.blue += b;
					}
				}

				if (skinnum == TC_RAINBOW)
				{
					UINT32 tempcolor;
					UINT16 colorbright;

					SETBRIGHTNESS(colorbright,blendcolor.s.red,blendcolor.s.green,blendcolor.s.blue);
					if (colorbright == 0)
						colorbright = 1; // no dividing by 0 please

					tempcolor = (brightness * blendcolor.s.red) / colorbright;
					tempcolor = min(255, tempcolor);
					cur->s.red = (UINT8)tempcolor;

					tempcolor = (brightness * blendcolor.s.green) / colorbright;
					tempcolor = min(255, tempcolor);
					cur->s.green = (UINT8)tempcolor;

					tempcolor = (brightness * blendcolor.s.blue) / colorbright;
					tempcolor = min(255, tempcolor);
					cur->s.blue = (UINT8)tempcolor;
					cur->s.alpha = image->s.alpha;
				}
				else
				{
					// Color strength depends on image alpha
					INT32 tempcolor;

					tempcolor = ((image->s.red * (255-blendimage->s.alpha)) / 255) + ((blendcolor.s.red * blendimage->s.alpha) / 255);
					tempcolor = min(255, tempcolor);
					cur->s.red = (UINT8)tempcolor;

					tempcolor = ((image->s.green * (255-blendimage->s.alpha)) / 255) + ((blendcolor.s.green * blendimage->s.alpha) / 255);
					tempcolor = min(255, tempcolor);
					cur->s.green = (UINT8)tempcolor;

					tempcolor = ((image->s.blue * (255-blendimage->s.alpha)) / 255) + ((blendcolor.s.blue * blendimage->s.alpha) / 255);
					tempcolor = min(255, tempcolor);
					cur->s.blue = (UINT8)tempcolor;
					cur->s.alpha = image->s.alpha;
				}

skippixel:

				// *Now* we can do Metal Sonic's flashing
				if (skinnum == TC_METALSONIC)
				{
					// Blend dark blue into white
					if (cur->s.alpha > 0 && cur->s.red == 0 && cur->s.green == 0 && cur->s.blue < 255 && cur->s.blue > 31)
					{
						// Sal: Invert non-blue
						cur->s.red = cur->s.green = (255 - cur->s.blue);
						cur->s.blue = 255;
					}

					cur->s.alpha = image->s.alpha;
				}
				else if (skinnum == TC_BOSS)
				{
					// Turn everything below a certain threshold white
					if ((image->s.red == image->s.green) && (image->s.green == image->s.blue) && image->s.blue < 127)
					{
						// Lactozilla: Invert the colors
						cur->s.red = cur->s.green = cur->s.blue = (255 - image->s.blue);
					}
				}
			}
		}

		cur++; image++;

		if (blendimage != NULL)
			blendimage++;
	}

	return;
}
#undef MODEL_PALETTE_COLOR

static void HWR_CreateBlendedTexture(patch_t *gpatch, patch_t *blendgpatch, GLMipmap_t *grMipmap, INT32 skinnum, skincolornum_t color)
{
	GLPatch_t *hwrPatch = gpatch->hardware;
	GLPatch_t *hwrBlendPatch = blendgpatch->hardware;
	const UINT32 size = (UINT32)gpatch->width * gpatch->height;

	if (grMipmap->width == 0)
	{
		grMipmap->width = gpatch->width;
		grMipmap->height = gpatch->height;
		grMipmap->flags = 0;
		grMipmap->format = GL_TEXFMT_RGBA;
	}

	Z_Free(grMipmap->data);
	RGBA_t *pixels = Z_Calloc(size * sizeof *pixels, PU_HWRMODELTEXTURE, &grMipmap->data);
	R_BlendModelPixels(hwrPatch->mipmap->data, hwrBlendPatch->mipmap->data, pixels,
		size, skinnum, color, pLocalPalette);
}

#undef SETBRIGHTNESS

static void HWR_GetBlendedTexture(patch_t *patch, patch_t *blendpatch, INT32 skinnum, const UINT8 *colormap, skincolornum_t color)
{
	// mostly copied from HWR_GetMappedPatch, hence the similarities and comment
	GLPatch_t *grPatch = patch->hardware;
	GLPatch_t *grBlendPatch = NULL;
	GLMipmap_t *grMipmap, *newMipmap;

	if (blendpatch == NULL || colormap == colormaps || colormap == NULL)
	{
		// Don't do any blending
		HWD.pfnSetTexture(grPatch->mipmap);
		return;
	}

	if ((blendpatch && (grBlendPatch = blendpatch->hardware) && grBlendPatch->mipmap->format)
		&& (patch->width != blendpatch->width || patch->height != blendpatch->height))
	{
		// Blend image exists, but it's bad.
		HWD.pfnSetTexture(grPatch->mipmap);
		return;
	}

	// search for the mipmap
	// skip the first (no colormap translated)
	for (grMipmap = grPatch->mipmap; grMipmap->nextcolormap; )
	{
		grMipmap = grMipmap->nextcolormap;
		if (grMipmap->colormap && grMipmap->colormap->source == colormap)
		{
			if (HWR_TextureHandle(grMipmap) && grMipmap->data)
			{
				if (memcmp(grMipmap->colormap->data, colormap, 256 * sizeof(UINT8)))
				{
					M_Memcpy(grMipmap->colormap->data, colormap, 256 * sizeof(UINT8));
					HWR_CreateBlendedTexture(patch, blendpatch, grMipmap, skinnum, color);
					HWR_InvalidateParkedTexture(grMipmap);
					HWD.pfnUpdateTexture(grMipmap);
				}
				else
					HWD.pfnSetTexture(grMipmap); // found the colormap, set it to the correct texture

				Z_ChangeTag(grMipmap->data, PU_HWRMODELTEXTURE_UNLOCKED);
				return;
			}
		}
	}

	// If here, the blended texture has not been created
	// So we create it

	//BP: WARNING: don't free it manually without clearing the cache of harware renderer
	//              (it have a liste of mipmap)
	//    this malloc is cleared in HWR_FreeColormapCache
	//    (...) unfortunately z_malloc fragment alot the memory :(so malloc is better
	newMipmap = calloc(1, sizeof (*newMipmap));
	if (newMipmap == NULL)
		I_Error("%s: Out of memory", "HWR_GetBlendedTexture");
	grMipmap->nextcolormap = newMipmap;

	newMipmap->colormap = Z_Calloc(sizeof(*newMipmap->colormap), PU_HWRPATCHCOLMIPMAP, NULL);
	newMipmap->colormap->source = colormap;
	M_Memcpy(newMipmap->colormap->data, colormap, 256 * sizeof(UINT8));

	HWR_CreateBlendedTexture(patch, blendpatch, newMipmap, skinnum, color);

	HWD.pfnSetTexture(newMipmap);
	Z_ChangeTag(newMipmap->data, PU_HWRMODELTEXTURE_UNLOCKED);
}

boolean R_AllowModel(mobj_t *mobj)
{
	return !P_MobjWasRemoved(mobj) && mobj->state >= states && mobj->state < states + NUMSTATES
		&& mobj->sprite2 != SPR2_SIGN && mobj->state != &states[S_PLAY_SIGN];
}

model_t *R_LoadModelGeometry(md2_t *definition)
{
	if (definition->error)
		return NULL;

	if (!definition->model)
	{
		if (definition->wad == UINT16_MAX)
		{
			char filename[MODEL_PATH_SIZE + 8];
			snprintf(filename, sizeof filename, "models/%s", definition->filename);
			definition->model = md2_readModel(filename);
		}
		else
		{
			const UINT16 lump = R_FindModelLump(definition->wad, definition->filename);
			size_t size;
			UINT8 *data = NULL;
			if (lump != INT16_MAX)
			{
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
				data = W_TakePrecachedModel(((lumpnum_t)definition->wad << 16) | lump, &size);
#endif
				if (!data)
					data = R_ReadModelLump(definition->wad, lump, MODEL_MAX_FILE_SIZE, &size);
			}
			if (data)
			{
				const precise_t started = I_GetPreciseTime();
				definition->model = LoadModelFromBuffer(definition->filename, data, size, PU_STATIC);
				I_ReportHitch("add-on model geometry preparation", started, 25);
				free(data);
			}
		}
		definition->error = definition->model == NULL;
	}

	return definition->model;
}

static boolean HWR_CanInterpolateModel(mobj_t *mobj, model_t *model)
{
	if (cv_glmodelinterpolation.value == 2) // Always interpolate
		return true;
	const size_t frame = mobj->frame & FF_FRAMEMASK;
	return frame < sizeof model->interpolate / sizeof model->interpolate[0] && model->interpolate[frame];
}

static boolean HWR_CanInterpolateSprite2(modelspr2frames_t *spr2frame)
{
	if (cv_glmodelinterpolation.value == 2) // Always interpolate
		return true;
	return spr2frame->interpolate;
}

static modelspr2frames_t *HWR_GetModelSprite2Frames(md2_t *md2, UINT16 spr2)
{
	if (!md2 || !md2->model)
		return NULL;

	boolean is_super = spr2 & SPR2F_SUPER;

	spr2 &= SPR2F_MASK;

	if (spr2 >= free_spr2)
		return NULL;

	if (is_super)
	{
		modelspr2frames_t *frames = md2->model->superspr2frames;
		if (frames && md2->model->superspr2frames[spr2].numframes)
			return &md2->model->superspr2frames[spr2];
	}

	if (md2->model->spr2frames && md2->model->spr2frames[spr2].numframes)
		return &md2->model->spr2frames[spr2];

	return NULL;
}

static UINT16 HWR_GetModelSprite2Num(md2_t *md2, skin_t *skin, UINT16 spr2, player_t *player)
{
	UINT16 super = 0;
	UINT8 i = 0;

	if (!md2 || !md2->model || !skin)
		return 0;

	while (!HWR_GetModelSprite2Frames(md2, spr2)
		&& spr2 != SPR2_STND
		&& ++i < 32) // recursion limiter
	{
		if (spr2 & SPR2F_SUPER)
		{
			super = SPR2F_SUPER;
			spr2 &= ~SPR2F_SUPER;
			continue;
		}

		switch(spr2)
		{
		// Normal special cases.
		case SPR2_JUMP:
			spr2 = ((player
					? player->charflags
					: skin->flags)
					& SF_NOJUMPSPIN) ? SPR2_SPNG : SPR2_ROLL;
			break;
		case SPR2_TIRE:
			spr2 = ((player
					? player->charability
					: skin->ability)
					== CA_SWIM) ? SPR2_SWIM : SPR2_FLY;
			break;
		// Use the handy list, that's what it's there for!
		default:
			spr2 = spr2defaults[spr2];
			break;
		}

		spr2 |= super;
	}

	if (i >= 32) // probably an infinite loop...
		spr2 = 0;

	return spr2;
}

// Adjust texture coords of model to fit into a patch's max_s and max_t
static void adjustTextureCoords(model_t *model, patch_t *patch)
{
	int i;
	GLPatch_t *gpatch = patch ? patch->hardware : NULL;

	if (!gpatch)
		return;

	for (i = 0; i < model->numMeshes; i++)
	{
		int j;
		mesh_t *mesh = &model->meshes[i];
		int numVertices;
		float *uvReadPtr = mesh->originaluvs;
		float *uvWritePtr;

		// i dont know if this is actually possible, just logical conclusion of structure in CreateModelVBOs
		if (!mesh->frames && !mesh->tinyframes) continue;

		if (mesh->frames) // again CreateModelVBO and CreateModelVBOTiny iterate like this so I'm gonna do that too
			numVertices = mesh->numTriangles * 3;
		else
			numVertices = mesh->numVertices;

		// if originaluvs points to uvs, we need to allocate new memory for adjusted uvs
		// the old uvs are kept around for use in possible readjustments
		if (mesh->uvs == mesh->originaluvs)
			mesh->uvs = Z_Malloc(numVertices * 2 * sizeof(float), PU_STATIC, NULL);

		uvWritePtr = mesh->uvs;

		// fix uvs (texture coordinates) to take into account that the actual texture
		// has empty space added until the next power of two
		for (j = 0; j < numVertices; j++)
		{
			*uvWritePtr++ = *uvReadPtr++ * gpatch->max_s;
			*uvWritePtr++ = *uvReadPtr++ * gpatch->max_t;
		}
	}
	// Save the values we adjusted the uvs for
	model->max_s = gpatch->max_s;
	model->max_t = gpatch->max_t;
}

static INT32 GetAnimDuration(mobj_t *mobj) //part of p_mobj's setplayermobjstate logic, used to make sure that anim durations are actually correct when the speed gets adjusted on players
{
	player_t *player = mobj->player;
	INT32 tics = mobj->state->tics;

	if (!(mobj->frame & FF_ANIMATE) && mobj->anim_duration) //set manually by something through lua
		return mobj->anim_duration;

	if (!player && mobj->type == MT_TAILSOVERLAY && mobj->tracer) //so tails overlays interpolate properly
		player = mobj->tracer->player;
	if (player)
	{
		if (player->panim == PA_EDGE && (player->charflags & SF_FASTEDGE))
			tics = 2;
		else if (player->powers[pw_tailsfly] && (!(player->mo->eflags & MFE_UNDERWATER) || (mobj->type == MT_PLAYER))) //tailsoverlay does not get adjusted from these rules when underwater
		{
			if (player->fly1 > 0)
				tics = 1;
			else if (!(player->mo->eflags & MFE_UNDERWATER))
				tics = 2;
			else
				tics = 4;
		}
		else if (!(disableSpeedAdjust || player->charflags & SF_NOSPEEDADJUST))
		{
			fixed_t speed;// = FixedDiv(player->speed, FixedMul(mobj->scale, player->mo->movefactor));
			if (player->panim == PA_FALL)
			{
				speed = FixedDiv(abs(mobj->momz), mobj->scale);
				if (speed < 10<<FRACBITS)
					tics = 4;
				else if (speed < 20<<FRACBITS)
					tics = 3;
				else if (speed < 30<<FRACBITS)
					tics = 2;
				else
					tics = 1;
			}
			else if (player->panim == PA_ABILITY2 && player->charability2 == CA2_SPINDASH)
			{
				fixed_t step = (player->maxdash - player->mindash)/4;
				speed = (player->dashspeed - player->mindash);
				if (speed > 3*step)
					tics = 1;
				else if (speed > step)
					tics = 2;
				else
					tics = 3;
			}
			else
			{
				speed = FixedDiv(player->speed, FixedMul(mobj->scale, player->mo->movefactor));
				if (player->panim == PA_ROLL || player->panim == PA_JUMP)
				{
					if (speed > 16<<FRACBITS)
						tics = 1;
					else
						tics = 2;
				}
				else if (P_IsObjectOnGround(mobj) || ((player->charability == CA_FLOAT || player->charability == CA_SLOWFALL) && player->secondjump == 1) || player->powers[pw_super]) // Only if on the ground or superflying.
				{
					if (player->panim == PA_WALK)
					{
						if (speed > 12<<FRACBITS)
							tics = 2;
						else if (speed > 6<<FRACBITS)
							tics = 3;
						else
							tics = 4;
					}
					else if ((player->panim == PA_RUN) || (player->panim == PA_DASH))
					{
						if (speed > 52<<FRACBITS)
							tics = 1;
						else
							tics = 2;
					}
				}
			}
		}
	}
	return tics;
}

//
// HWR_DrawModel
//

void R_GetModelAnimation(md2_t *md2, mobj_t *mobj, modelanimation_t *animation)
{
	const model_t *model = md2->model;
	if (model->numMeshes <= 0 || model->meshes[0].numFrames <= 0)
	{
		*animation = (modelanimation_t){0, -1, 0.0f, 0.0f};
		return;
	}

	INT32 frame, mod, nextFrame = -1;
	const INT32 sprite_frame = mobj->frame & FF_FRAMEMASK;
	float durs = GetAnimDuration(mobj);
	float tics = (float)mobj->tics;
	modelspr2frames_t *spr2frames = NULL;
	UINT16 spr2 = 0;
	if (tics > durs)
		durs = tics;

	if (mobj->frame & FF_ANIMATE)
	{
		// set duration and tics to be the correct values for FF_ANIMATE states
		durs = (float)mobj->state->var2;
		tics = (float)mobj->anim_duration;
	}

	frame = sprite_frame;
	if (mobj->skin && mobj->sprite == SPR_PLAY)
	{
		spr2 = HWR_GetModelSprite2Num(md2, mobj->skin, mobj->sprite2, mobj->player);
		spr2frames = HWR_GetModelSprite2Frames(md2, spr2);
	}
	if (spr2frames)
	{
		spritedef_t *defaultdef = P_GetSkinSpritedef(mobj->skin, spr2);
		mod = spr2frames->numframes;
#ifndef DONTHIDEDIFFANIMLENGTH // by default, different anim length is masked by the mod
		if (mod > (INT32)defaultdef->numframes)
			mod = defaultdef->numframes;
#endif
		if (!mod)
			mod = 1;
		frame = spr2frames->frames[frame % mod];
	}
	else
	{
		mod = md2->model->meshes[0].numFrames;
		if (!mod)
			mod = 1;
	}

#ifdef USE_MODEL_NEXTFRAME
	// Keep the end of a finite frame at its target pose. Negative state tics mean an indefinite frame.
	if (tics >= 0.0f)
		tics = max(0.0f, tics - FixedToFloat(rendertimefrac));
	const statenum_t successor = mobj->state->nextstate;
	state_t *nextstate = successor > S_NULL && successor < NUMSTATES ? &states[successor] : NULL;

#define INTERPOLERATION_LIMIT (TICRATE * 0.25f)

	if (cv_glmodelinterpolation.value && durs > 0.0f && tics >= 0.0f && tics <= durs && tics <= INTERPOLERATION_LIMIT)
	{
		if (durs > INTERPOLERATION_LIMIT)
			durs = INTERPOLERATION_LIMIT;

		if (spr2frames && HWR_CanInterpolateSprite2(spr2frames))
		{
			boolean same_animation = (mobj->frame & FF_ANIMATE) != 0;
			if (!same_animation && nextstate && nextstate->sprite == SPR_PLAY)
			{
				const UINT16 next_spr2 = P_ApplySuperFlagToSprite2(P_GetStateSprite2(nextstate), mobj);
				same_animation = P_GetSkinSprite2(mobj->skin, next_spr2, mobj->player) == mobj->sprite2;
			}
			if (same_animation)
			{
				const INT32 next = sprite_frame % mod + 1;
				if (next < mod || !(mobj->state->frame & FF_SPR2ENDSTATE))
					nextFrame = spr2frames->frames[next % mod];
			}
		}
		else if (!spr2frames && HWR_CanInterpolateModel(mobj, md2->model))
		{
			if (mobj->frame & FF_ANIMATE)
			{
				// The state ticker treats var1 as an inclusive offset from the starting frame.
				const INT32 first = mobj->state->frame & FF_FRAMEMASK;
				const INT32 next = sprite_frame + 1;
				const INT64 last = (INT64)first + mobj->state->var1;
				nextFrame = (next > last ? first : next) % mod;
			}
			else if (nextstate && nextstate->sprite == mobj->sprite
				&& !(mobj->player && successor == S_PLAY_WAIT && mobj->state == &states[S_PLAY_STND]))
			{
				// A different sprite can have an unrelated model and frame numbering.
				nextFrame = (nextstate->frame & FF_FRAMEMASK) % mod;
			}
		}
	}
#undef INTERPOLERATION_LIMIT
#endif

	MD3_PrepareModelFrames(model, frame, nextFrame);
	*animation = (modelanimation_t){frame, nextFrame, durs, tics};
}

static INT32 R_ModelTranslationType(const mobj_t *mobj)
{
	INT32 skinnum = TC_DEFAULT;

	if ((mobj->flags & (MF_ENEMY|MF_BOSS)) && (mobj->flags2 & MF2_FRET) && !(mobj->flags & MF_GRENADEBOUNCE) && (leveltime & 1)) // Bosses "flash"
	{
		if (mobj->type == MT_CYBRAKDEMON || mobj->colorized)
			skinnum = TC_ALLWHITE;
		else if (mobj->type == MT_METALSONIC_BATTLE)
			skinnum = TC_METALSONIC;
		else
			skinnum = TC_BOSS;
	}
	else if ((skincolornum_t)mobj->color != SKINCOLOR_NONE)
	{
		if (mobj->colorized)
			skinnum = TC_RAINBOW;
		else if (mobj->player && mobj->player->dashmode >= DASHMODE_THRESHOLD
			&& (mobj->player->charflags & SF_DASHMODE)
			&& ((leveltime/2) & 1))
		{
			if (mobj->player->charflags & SF_MACHINE)
				skinnum = TC_DASHMODE;
			else
				skinnum = TC_RAINBOW;
		}
		else if (mobj->skin && mobj->sprite == SPR_PLAY)
			skinnum = ((skin_t*)mobj->skin)->skinnum;
		else
			skinnum = TC_DEFAULT;
	}

	return skinnum;
}

struct software_model_image_s
{
	void *pixels, *blend;
	INT32 width, height;
};

static struct {
	const struct software_model_image_s *image;
	INT32 translation;
	skincolornum_t color;
	UINT16 *pixels;
	const RGBA_t *rgba;
	RGBA_t *blended_rgba;
} software_model_variants[8];

static void R_FreeSoftwareModelImage(struct software_model_image_s *image)
{
	if (!image)
		return;
	for (size_t i = 0; i < sizeof software_model_variants / sizeof software_model_variants[0]; i++)
		if (software_model_variants[i].image == image)
		{
			software_model_variants[i].image = NULL;
			free(software_model_variants[i].blended_rgba);
			software_model_variants[i].blended_rgba = NULL;
			software_model_variants[i].rgba = NULL;
		}

	if (image->pixels)
		Z_Free(image->pixels);
	if (image->blend)
		Z_Free(image->blend);
	Z_Free(image);
}

static void R_ReleaseSoftwareModelImage(md2_t *model)
{
	if (!model->shared_texture || model->software_image != model->shared_texture->software_image)
		R_FreeSoftwareModelImage(model->software_image);
	model->software_image = NULL;
}

static boolean R_ReadSoftwareModelImage(UINT16 wad, const char *filename, void **data, INT32 *width, INT32 *height)
{
#ifdef HAVE_PNG
	if (PNG_Load(wad, filename, width, height, data, PU_STATIC))
		return true;
#endif
	return PCX_Load(wad, filename, width, height, data, PU_STATIC) != 0;
}

const UINT16 *R_GetSoftwareModelTexture(md2_t *definition, const mobj_t *mobj,
	skincolornum_t color, INT32 *width, INT32 *height, const RGBA_t **rgba)
{
	static colorlookup_t lookup;

	static size_t next_variant;

#if defined(HAVE_PNG) && !defined(NO_PNG_LUMPS)
	if (!definition->software_image)
		R_ShareModelPNG(definition, true);
#endif
	struct software_model_image_s *image = definition->software_image;
	if (!image)
	{
		image = Z_Calloc(sizeof *image, PU_STATIC, NULL);
		definition->software_image = image;
#if defined(HAVE_PNG) && !defined(NO_PNG_LUMPS)
		shared_model_texture_t *shared = definition->shared_texture;
		if (shared && R_DecodeArchiveModelPNG(definition->wad, definition->filename, shared->png,
			shared->size, &image->width, &image->height, &image->pixels, PU_STATIC))
			shared->software_image = image;
		else
#endif
		if (R_ReadSoftwareModelImage(definition->wad, definition->filename, &image->pixels, &image->width, &image->height))
		{
			char mask[MODEL_PATH_SIZE + 16];
			INT32 mask_width, mask_height;
			memcpy(mask, definition->filename, sizeof definition->filename);
			FIL_ForceExtension(mask, "_blend.png");
			if (R_ReadSoftwareModelImage(definition->wad, mask, &image->blend, &mask_width, &mask_height)
				&& (mask_width != image->width || mask_height != image->height))
				Z_Free(image->blend);
		}
	}
	if (!image->pixels)
		return NULL;

	if (!lookup.init || memcmp(lookup.palette, pMasterPalette, sizeof lookup.palette))
	{
		InitColorLUT(&lookup, pMasterPalette, false);
		for (size_t i = 0; i < sizeof software_model_variants / sizeof software_model_variants[0]; i++)
			software_model_variants[i].image = NULL;
	}

	const INT32 translation = image->blend ? R_ModelTranslationType(mobj) : TC_DEFAULT;
	if (!image->blend)
		color = SKINCOLOR_NONE;
	*width = image->width;
	*height = image->height;
	for (size_t i = 0; i < sizeof software_model_variants / sizeof software_model_variants[0]; i++)
	{
		if (software_model_variants[i].image == image && software_model_variants[i].translation == translation && software_model_variants[i].color == color)
		{
			*rgba = software_model_variants[i].rgba;
			return software_model_variants[i].pixels;
		}
	}

	const UINT32 size = (UINT32)image->width * image->height;
	const size_t slot = next_variant++ % (sizeof software_model_variants / sizeof software_model_variants[0]);
	UINT16 *target = realloc(software_model_variants[slot].pixels, size * sizeof *target);
	if (!target)
		return NULL;
	software_model_variants[slot].pixels = target;
	software_model_variants[slot].image = NULL;

	const RGBA_t *pixels = image->pixels;
	RGBA_t *blended = NULL;
	if (image->blend && (color != SKINCOLOR_NONE || translation != TC_DEFAULT))
	{
		blended = calloc(size, sizeof *blended);
		if (blended)
		{
			R_BlendModelPixels(pixels, image->blend, blended, size, translation, color, pMasterPalette);
			pixels = blended;
		}
	}
	const precise_t started = I_GetPreciseTime();
	for (UINT32 i = 0; i < size; i++)
	{
		const byteColor_t pixel = pixels[i].s;
		if (pixel.alpha < 128)
		{
			target[i] = 0;
			continue;
		}
		const UINT16 cached = lookup.table[CLUTINDEX(pixel.red, pixel.green, pixel.blue)];
		const UINT8 index = cached < 256 ? (UINT8)cached
			: GetColorLUT(&lookup, pixel.red, pixel.green, pixel.blue);
		target[i] = 0xff00 | index;
	}
	I_ReportHitch("Software model texture color conversion", started, 25);
	free(software_model_variants[slot].blended_rgba);
	software_model_variants[slot].blended_rgba = blended;
	software_model_variants[slot].rgba = pixels;
	*rgba = pixels;

	software_model_variants[slot].image = image;
	software_model_variants[slot].translation = translation;
	software_model_variants[slot].color = color;
	return target;
}

#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
boolean R_SoftwareModelAssetsPending(md2_t *model)
{
	if (model->error || (model->model && model->software_image))
		return false;

	render_precache_state_t geometry, texture;
	R_PrecacheModelAssets(model, &geometry, &texture);
	return geometry == RENDER_ASSET_PENDING || texture == RENDER_ASSET_PENDING;
}
#endif

static void R_GetModelLighting(mobj_t *mobj, fixed_t height, UINT8 *light_level, extracolormap_t **colormap)
{
	sector_t *sector = mobj->subsector->sector;
	INT32 light = sector->lightlevel;
	*colormap = sector->extra_colormap;
	if (sector->numlights)
	{
		const INT32 layer = R_GetPlaneLight(sector, height, false);
		light = *sector->lightlist[layer].lightlevel;
		*colormap = *sector->lightlist[layer].extra_colormap;
	}

	if (R_ThingIsFullDark(mobj))
		*light_level = 0;
	else if (R_ThingIsSemiBright(mobj))
		*light_level = (UINT8)(128 + (light >> 1));
	else if (R_ThingIsFullBright(mobj))
		*light_level = 255;
	else
		*light_level = (UINT8)max(min(255, light), 0);
}

RGBA_t R_SoftwareModelLighting(mobj_t *mobj, fixed_t height, boolean use_colormap)
{
	if (!mobj->subsector)
		return (RGBA_t){.rgba = 0xFFFFFFFF};
	UINT8 light_level;
	extracolormap_t *colormap;
	R_GetModelLighting(mobj, height, &light_level, &colormap);
	return HWR_ModulatedLight(light_level, use_colormap ? colormap : NULL);
}

boolean HWR_DrawModel(gl_vissprite_t *spr)
{
	md2_t *md2;

	FTransform p;
	FSurfaceInfo Surf;

	if (!cv_glmodels.value)
		return false;

	if (spr->precip)
		return false;






	if (!R_AllowModel(spr->mobj))
		return false;

	md2 = HWR_ModelForMobj(spr->mobj);
	if (!md2)
		return false;
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
	if (!md2->model || !md2->grpatch)
	{
		render_precache_state_t geometry, texture;
		R_PrecacheModelAssets(md2, &geometry, &texture);
		if (texture == RENDER_ASSET_READY)
			md2_loadTexture(md2);
		if (geometry == RENDER_ASSET_READY)
			R_LoadModelGeometry(md2);
		if (geometry == RENDER_ASSET_PENDING || texture == RENDER_ASSET_PENDING)
			return false;
	}
#endif

	memset(&p, 0x00, sizeof(FTransform));

	if (spr->mobj->subsector)
	{
		UINT8 light_level;
		extracolormap_t *colormap;
		R_GetModelLighting(spr->mobj, spr->mobj->z + spr->mobj->height, &light_level, &colormap);
		HWR_Lighting(&Surf, light_level, colormap);
	}
	else
		Surf.PolyColor.rgba = 0xFFFFFFFF;

	// Look at HWR_ProjectSprite for more
	{
		patch_t *gpatch, *blendgpatch;
		GLPatch_t *hwrPatch = NULL, *hwrBlendPatch = NULL;
		const boolean papersprite = (R_ThingIsPaperSprite(spr->mobj) && !R_ThingIsFloorSprite(spr->mobj));
		const UINT8 flip = (UINT8)(!(spr->mobj->eflags & MFE_VERTICALFLIP) != !R_ThingVerticallyFlipped(spr->mobj));
		const UINT8 hflip = (UINT8)(!(spr->mobj->mirrored) != !R_ThingHorizontallyFlipped(spr->mobj));
		spritedef_t *sprdef;
		spriteframe_t *sprframe;
		interpmobjstate_t interp;

		if (R_UsingFrameInterpolation() && !paused)
		{
			R_InterpolateMobjState(spr->mobj, rendertimefrac, &interp);
		}
		else
		{
			R_InterpolateMobjState(spr->mobj, FRACUNIT, &interp);
		}

		// Make linkdraw objects use their tracer's alpha value
		fixed_t newalpha = spr->mobj->alpha;
		if ((spr->mobj->flags2 & MF2_LINKDRAW) && spr->mobj->tracer)
			newalpha = spr->mobj->tracer->alpha;

		INT32 blendmode;
		if (spr->mobj->frame & FF_BLENDMASK)
			blendmode = ((spr->mobj->frame & FF_BLENDMASK) >> FF_BLENDSHIFT) + 1;
		else
			blendmode = spr->mobj->blendmode;

		if (spr->mobj->frame & FF_TRANSMASK)
			Surf.PolyFlags = HWR_SurfaceBlend(blendmode, (spr->mobj->frame & FF_TRANSMASK)>>FF_TRANSSHIFT, &Surf);
		else
		{
			Surf.PolyColor.s.alpha = (spr->mobj->flags2 & MF2_SHADOW) ? 0x40 : 0xff;



			Surf.PolyFlags = (newalpha < FRACUNIT && (blendmode <= AST_COPY || blendmode >= AST_OVERLAY))
				? PF_Translucent : HWR_GetBlendModeFlag(blendmode);
		}

		Surf.PolyColor.s.alpha = FixedMul(newalpha, Surf.PolyColor.s.alpha);

		// don't forget to enable the depth test because we can't do this
		// like before: model polygons are not sorted

		// texture loading before model init, so it knows if sprite graphics are used, which
		// means that texture coordinates have to be adjusted
		gpatch = md2->grpatch;
		if (gpatch)
			hwrPatch = ((GLPatch_t *)gpatch->hardware);

		if (!gpatch || !hwrPatch || !hwrPatch->mipmap
		|| ((!hwrPatch->mipmap->format || !HWR_TextureHandle(hwrPatch->mipmap)) && !md2->notexturefile))
			md2_loadTexture(md2);

		// Load it again, because it isn't being loaded into gpatch after md2_loadtexture...
		gpatch = md2->grpatch;
		if (gpatch)
			hwrPatch = ((GLPatch_t *)gpatch->hardware);

		// Load blend texture
		blendgpatch = md2->blendgrpatch;
		if (blendgpatch)
			hwrBlendPatch = ((GLPatch_t *)blendgpatch->hardware);

		if (!md2->noblendfile && (gpatch && hwrPatch && hwrPatch->mipmap && hwrPatch->mipmap->format) // don't load the blend texture if the base texture isn't available
			&& (!blendgpatch || !hwrBlendPatch || !hwrBlendPatch->mipmap
			|| !hwrBlendPatch->mipmap->format || !HWR_TextureHandle(hwrBlendPatch->mipmap)))
			md2_loadBlendTexture(md2);

		// Load it again, because it isn't being loaded into blendgpatch after md2_loadblendtexture...
		blendgpatch = md2->blendgrpatch;
		if (blendgpatch)
			hwrBlendPatch = ((GLPatch_t *)blendgpatch->hardware);

		if (!R_LoadModelGeometry(md2))
			return false;
		if (!md2->hardware_prepared)
		{
			md2_printModelInfo(md2->model);
			if (!gpatch || !hwrPatch || !hwrPatch->mipmap || !hwrPatch->mipmap->format)
			{
				patch_t *spritepatch = HWR_GetVisSpritePatch(spr);
				if (!spritepatch)
					return false;
				adjustTextureCoords(md2->model, spritepatch);
			}
			md2->model->vbo_max_s = md2->model->max_s;
			md2->model->vbo_max_t = md2->model->max_t;
			HWD.pfnCreateModelVBOs(md2->model);
			md2->hardware_prepared = true;
		}

		//HWD.pfnSetBlend(blend); // This seems to actually break translucency?
		//Hurdler: arf, I don't like that implementation at all... too much crappy

		if (gpatch && hwrPatch && hwrPatch->mipmap && hwrPatch->mipmap->format) // else if meant that if a texture couldn't be loaded, it would just end up using something else's texture
		{
			const INT32 skinnum = R_ModelTranslationType(spr->mobj);
			// Translation or skin number found
			HWR_GetBlendedTexture(gpatch, blendgpatch, skinnum, spr->colormap, (skincolornum_t)spr->mobj->color);
		}
		else // Sprite
		{
			patch_t *spritepatch = HWR_GetVisSpritePatch(spr);
			if (!spritepatch)
				return false;
			// Check if sprite dimensions are different from previously used sprite.
			// If so, uvs need to be readjusted.
			// Comparing floats with the != operator here should be okay because they
			// are just copies of glpatches' max_s and max_t values.
			// Instead of the != operator, memcmp is used to avoid a compiler warning.
			if (memcmp(&(hwrPatch->max_s), &(md2->model->max_s), sizeof(md2->model->max_s)) != 0 ||
				memcmp(&(hwrPatch->max_t), &(md2->model->max_t), sizeof(md2->model->max_t)) != 0)
				adjustTextureCoords(md2->model, spritepatch);
			HWR_GetMappedSpritePatch(spritepatch, spr->colormap);
		}

		modelanimation_t animation;
		R_GetModelAnimation(md2, spr->mobj, &animation);

		if (spr->mobj->type == MT_OVERLAY) // Handle overlays
			R_ThingOffsetOverlay(spr->mobj, &interp.x, &interp.y);
		//Hurdler: it seems there is still a small problem with mobj angle
		p.x = FIXED_TO_FLOAT(interp.x);
		p.y = FIXED_TO_FLOAT(interp.y)+md2->offset;

		if (flip)
			p.z = FIXED_TO_FLOAT(interp.z + interp.height);
		else
			p.z = FIXED_TO_FLOAT(interp.z);

		if (spr->mobj->skin && spr->mobj->sprite == SPR_PLAY)
			sprdef = P_GetSkinSpritedef(spr->mobj->skin, spr->mobj->sprite2);
		else
			sprdef = &sprites[spr->mobj->sprite];
		sprframe = &sprdef->spriteframes[spr->mobj->frame & FF_FRAMEMASK];

		if (sprframe->rotate || papersprite)
		{
			fixed_t anglef = AngleFixed(interp.angle);

			p.angley = FIXED_TO_FLOAT(anglef);
		}
		else
		{
			const fixed_t anglef = AngleFixed((R_PointToAngle(interp.x, interp.y))-ANGLE_180);
			p.angley = FIXED_TO_FLOAT(anglef);
		}

		{
			fixed_t anglef = AngleFixed(R_ModelRotationAngle(&interp));

			p.rollangle = 0.0f;

			if (anglef)
			{
				fixed_t camAngleDiff = AngleFixed(viewangle) - FLOAT_TO_FIXED(p.angley); // dumb reconversion back, I know

				p.rollangle = FIXED_TO_FLOAT(anglef);
				p.roll = true;

				// rotation pivot
				p.centerx = FIXED_TO_FLOAT(interp.radius / 2);
				p.centery = FIXED_TO_FLOAT(interp.height / 2);

				// rotation axes relative to camera
				p.rollx = FIXED_TO_FLOAT(FINECOSINE(FixedAngle(camAngleDiff) >> ANGLETOFINESHIFT));
				p.rollz = FIXED_TO_FLOAT(FINESINE(FixedAngle(camAngleDiff) >> ANGLETOFINESHIFT));
			}
		}

#if 0
		p.anglez = FIXED_TO_FLOAT(AngleFixed(interp.pitch));
		p.anglex = FIXED_TO_FLOAT(AngleFixed(interp.roll));
#else
		p.anglez = 0.f;
		p.anglex = 0.f;
#endif

		p.flip = atransform.flip;
		p.mirror = atransform.mirror;

		if (HWR_UseShader())
			HWD.pfnSetShader(HWR_GetShaderFromTarget(SHADER_MODEL));
		{
			float this_scale = FIXED_TO_FLOAT(interp.scale);

			float xs = this_scale * FIXED_TO_FLOAT(interp.spritexscale);
			float ys = this_scale * FIXED_TO_FLOAT(interp.spriteyscale);

			float ox = xs * FIXED_TO_FLOAT(interp.spritexoffset);
			float oy = ys * FIXED_TO_FLOAT(interp.spriteyoffset);

			// offset perpendicular to the camera angle
			p.x -= ox * gl_viewsin;
			p.y += ox * gl_viewcos;
			p.z += oy;

			HWD.pfnDrawModel(md2->model, animation.frame, animation.duration, animation.tics,
				animation.next, &p, md2->scale * xs, md2->scale * ys, flip, hflip, &Surf);
		}
	}
	return true;
}

#endif //HWRENDER
