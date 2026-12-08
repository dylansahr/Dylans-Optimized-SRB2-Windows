// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 1998-2000 by DooM Legacy Team.
// Copyright (C) 1999-2023 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file hw_md2.h
/// \brief 3D Model Handling
///	Inspired from md2.h by Mete Ciragan (mete@swissquake.ch)

#ifndef _HW_MD2_H_
#define _HW_MD2_H_

#include "hw_glob.h"
#include "hw_model.h"

#if defined(_MSC_VER)
#pragma pack()
#endif

#define MODEL_PATH_SIZE 240

typedef struct md2_s
{
	char        filename[MODEL_PATH_SIZE];
	UINT16      wad;
	float       scale;
	float       offset;
	model_t     *model;
	void        *grpatch;
	struct shared_model_texture_s *shared_texture;
	boolean     notexturefile; // true if texture file was not found
	void        *blendgrpatch;
	boolean     noblendfile; // true if blend texture file was not found
	boolean     found;
	boolean     error;
	boolean     hardware_prepared;
	struct software_model_image_s *software_image;
	struct
	{
		float min[3], max[3];
		INT32 frame, next;
		boolean ready, valid;
	} software_bounds;
} md2_t;

typedef struct
{
	INT32 frame, next;
	float duration, tics;
} modelanimation_t;

extern md2_t md2_models[NUMSPRITES];
extern md2_t *md2_playermodels;
extern size_t md2_numplayermodels;

void HWR_InitModels(void);
void HWR_LoadModels(void);
#ifdef HAVE_ARCHIVE_RENDER_PRECACHE
void HWR_QueuePlayerModel(INT32 skinnum);
boolean R_SoftwareModelAssetsPending(md2_t *definition);
#endif
#ifdef HAVE_SDL
size_t HWR_ImportModelPack(const char *path, size_t *missing, const char **error);
#endif
md2_t *HWR_ModelForMobj(const mobj_t *mobj);
model_t *R_LoadModelGeometry(md2_t *definition);
boolean R_AllowModel(mobj_t *mobj);
void R_GetModelAnimation(md2_t *definition, mobj_t *mobj, modelanimation_t *animation);
const UINT16 *R_GetSoftwareModelTexture(md2_t *definition, const mobj_t *mobj,
	skincolornum_t color, INT32 *width, INT32 *height, const RGBA_t **rgba);
RGBA_t R_SoftwareModelLighting(mobj_t *mobj, fixed_t height, boolean use_colormap);
boolean HWR_DrawModel(gl_vissprite_t *spr);

#define PLAYERMODELPREFIX "PLAYER"

#endif // _HW_MD2_H_
