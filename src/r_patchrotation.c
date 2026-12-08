// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 2020-2023 by Lactozilla.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file  r_patchrotation.c
/// \brief Patch rotation.




#include "doomdef.h"

#include "r_patchrotation.h"
#include "r_things.h" // FEETADJUST (todo: is this needed anymore? -- Monster Iestyn 21 Sep 2023 )
#include "z_zone.h"
#include "w_wad.h"
#include "r_main.h" // R_PointToAngle
#include "command.h"
#include "i_system.h"
#include "i_time.h"

#ifdef ROTSPRITE
fixed_t rollcosang[ROTANGLES];
fixed_t rollsinang[ROTANGLES];

static CV_PossibleValue_t rotspritecache_cons_t[] = {
	{-1, "Auto"}, {0, "Unlimited"}, {64, "64 MB"}, {128, "128 MB"},
	{256, "256 MB"}, {512, "512 MB"}, {1024, "1024 MB"}, {0, NULL}};




consvar_t cv_rotspritecache = CVAR_INIT ("rotspritecache", "Auto", CV_SAVE, rotspritecache_cons_t, NULL);

static size_t rotatedcachecost;
static size_t rotatedcachehighwater;
static size_t rotatedcacheentries;
static size_t rotatedcachefallbacks;
static size_t rotatedcacherejections;
static size_t rotatedcacheautolimit;
static tic_t rotatedcacheautocheck;

static size_t RotatedPatch_AutoCacheLimit(void)
{
	const size_t megabyte = (size_t)1 << 20;
	const size_t minimum = (sizeof(void *) >= 8 ? 128u : 64u) * megabyte;
	const size_t maximum = (sizeof(void *) >= 8 ? 512u : 192u) * megabyte;
	tic_t now = I_GetTime();
	size_t total = 0, available, limit;

	if (rotatedcacheautolimit && now >= rotatedcacheautocheck
	&& now - rotatedcacheautocheck < TICRATE)
		return rotatedcacheautolimit;

	available = I_GetFreeMem(&total);
	limit = total ? total / 32 : minimum;
	if (limit < minimum)
		limit = minimum;
	if (limit > maximum)
		limit = maximum;


	if (available && limit > available / 4)
		limit = available / 4;
	if (limit < 32u * megabyte)
		limit = 32u * megabyte;

	rotatedcacheautolimit = limit;
	rotatedcacheautocheck = now;
	return limit;
}

static size_t RotatedPatch_CacheLimit(void)
{
	if (cv_rotspritecache.value < 0)
		return RotatedPatch_AutoCacheLimit();
	if (cv_rotspritecache.value == 0)
		return 0;

	if ((size_t)cv_rotspritecache.value > ((size_t)-1 >> 20))
		return (size_t)-1;

	return (size_t)cv_rotspritecache.value << 20;
}

static boolean RotatedPatch_CacheHasRoom(size_t cost)
{
	size_t limit = RotatedPatch_CacheLimit();

	if (!limit)
		return true;
	if (rotatedcachecost >= limit)
		return false;
	return cost <= limit - rotatedcachecost;
}

static patch_t *RotatedPatch_FindNearest(rotsprite_t *rotsprite, INT32 angle, boolean flip)
{
	INT32 distance;
	INT32 base = flip ? rotsprite->angles : 0;

	for (distance = 1; distance < rotsprite->angles; distance++)
	{
		INT32 lower = (angle - distance + rotsprite->angles) % rotsprite->angles;
		INT32 upper = (angle + distance) % rotsprite->angles;


		if (lower && rotsprite->patches[base + lower])
			return rotsprite->patches[base + lower];
		if (upper && rotsprite->patches[base + upper])
			return rotsprite->patches[base + upper];
	}

	return NULL;
}

static size_t RotatedPatch_MemoryCost(patch_t *patch)
{
	size_t cost = sizeof(*patch);
	size_t pixels = 0;
	size_t posts = 0;
	size_t area;
	size_t cachetexturewidth = 1;
	size_t cachetextureheight = 1;
	INT32 x;

	if (patch->width <= 0 || patch->height <= 0)
		return cost;


	while (cachetexturewidth < (size_t)patch->width)
		cachetexturewidth <<= 1;
	while (cachetextureheight < (size_t)patch->height)
		cachetextureheight <<= 1;
	if (cachetexturewidth > (size_t)-1 / cachetextureheight)
		return (size_t)-1;
	area = cachetexturewidth * cachetextureheight;
	if (area > ((size_t)-1 - cost) / 4)
		return (size_t)-1;
	cost += area * 4;

	if ((size_t)patch->width > ((size_t)-1 - cost) / sizeof(column_t))
		return (size_t)-1;
	cost += (size_t)patch->width * sizeof(column_t);

	for (x = 0; x < patch->width; x++)
	{
		size_t p;
		column_t *column = &patch->columns[x];

		if (column->num_posts > (size_t)-1 - posts)
			return (size_t)-1;
		posts += column->num_posts;

		for (p = 0; p < column->num_posts; p++)
		{
			if (column->posts[p].length > (size_t)-1 - pixels)
				return (size_t)-1;
			pixels += column->posts[p].length;
		}
	}

	if (posts > ((size_t)-1 - cost) / sizeof(post_t))
		return (size_t)-1;
	cost += posts * sizeof(post_t);
	if (pixels > (size_t)-1 - cost)
		return (size_t)-1;

	return cost + pixels;
}

void R_RotatedPatchCacheEntryFreed(size_t cost)
{
	if (cost >= rotatedcachecost)
		rotatedcachecost = 0;
	else
		rotatedcachecost -= cost;

	if (rotatedcacheentries)
		rotatedcacheentries--;
}

void R_RotatedPatchCacheStats_f(void)
{
	CONS_Printf("Rotated sprite cache: %lu MB used / ", (unsigned long)(rotatedcachecost >> 20));
	if (cv_rotspritecache.value < 0)
		CONS_Printf("auto (%lu MB current limit)\n",
			(unsigned long)(RotatedPatch_CacheLimit() >> 20));
	else if (cv_rotspritecache.value)
		CONS_Printf("%d MB limit\n", cv_rotspritecache.value);
	else
		CONS_Printf("unlimited\n");
	CONS_Printf("Entries: %lu, peak: %lu MB, nearest-angle fallbacks: %lu, rejected allocations: %lu\n",
		(unsigned long)rotatedcacheentries,
		(unsigned long)(rotatedcachehighwater >> 20),
		(unsigned long)rotatedcachefallbacks,
		(unsigned long)rotatedcacherejections);
}

angle_t R_ModelRotationAngle(interpmobjstate_t *interp)
{
	return interp->spriteroll;
}

angle_t R_SpriteRotationAngle(interpmobjstate_t *interp)
{
#if 0
	angle_t viewingAngle = R_PointToAngle(interp->x, interp->y);

	fixed_t pitchMul = -FINESINE(viewingAngle >> ANGLETOFINESHIFT);
	fixed_t rollMul = FINECOSINE(viewingAngle >> ANGLETOFINESHIFT);

	angle_t rollOrPitch = FixedMul(interp->pitch, pitchMul) + FixedMul(interp->roll, rollMul);

	return (rollOrPitch + R_ModelRotationAngle(interp));
#else
	return R_ModelRotationAngle(interp);
#endif
}

INT32 R_GetRollAngle(angle_t rollangle)
{
	const UINT64 rounded = (UINT64)rollangle * ROTANGLES + ((UINT64)1 << 31);
	return (INT32)((rounded >> 32) % ROTANGLES);
}

patch_t *Patch_GetRotated(patch_t *patch, INT32 angle, boolean flip)
{
	rotsprite_t *rotsprite = patch->rotated;
	patch_t *rotated;
	if (rotsprite == NULL || angle < 1 || angle >= ROTANGLES)
		return NULL;

	if (flip)
		angle += rotsprite->angles;

	rotated = rotsprite->patches[angle];
	if (rotated)
		return rotated;

	return RotatedPatch_FindNearest(rotsprite, angle % rotsprite->angles, flip);
}

void R_GetSpriteRotationPivot(const spriteinfo_t *info, size_t frame, const patch_t *patch, INT32 *x, INT32 *y)
{
	*x = info->available ? info->pivot[frame].x : patch->leftoffset;
	*y = info->available ? info->pivot[frame].y : patch->height / 2;
}

patch_t *Patch_GetRotatedSprite(
	spriteframe_t *sprite,
	size_t frame, size_t spriteangle,
	boolean flip,
	void *info, INT32 rotationangle)
{
	rotsprite_t *rotsprite = sprite->rotated[spriteangle];
	spriteinfo_t *sprinfo = (spriteinfo_t *)info;
	INT32 idx = rotationangle;

	if (rotationangle < 1 || rotationangle >= ROTANGLES)
		return NULL;

	if (rotsprite == NULL)
	{
		rotsprite = RotatedPatch_Create(ROTANGLES);
		sprite->rotated[spriteangle] = rotsprite;
	}

	if (flip)
		idx += rotsprite->angles;

	if (rotsprite->patches[idx] == NULL)
	{
		patch_t *patch;
		INT32 xpivot = 0, ypivot = 0;
		lumpnum_t lump = sprite->lumppat[spriteangle];

		if (lump == LUMPERROR)
			return NULL;

		patch = W_CachePatchNum(lump, PU_SPRITE);

		R_GetSpriteRotationPivot(sprinfo, frame, patch, &xpivot, &ypivot);

		if (!RotatedPatch_DoRotation(rotsprite, patch, rotationangle, xpivot, ypivot, flip))
		{
			rotatedcachefallbacks++;
			return RotatedPatch_FindNearest(rotsprite, rotationangle, flip);
		}
	}

	return rotsprite->patches[idx];
}

void Patch_Rotate(patch_t *patch, INT32 angle, INT32 xpivot, INT32 ypivot, boolean flip)
{
	if (patch->rotated == NULL)
		patch->rotated = RotatedPatch_Create(ROTANGLES);
	RotatedPatch_DoRotation(patch->rotated, patch, angle, xpivot, ypivot, flip);
}

rotsprite_t *RotatedPatch_Create(INT32 numangles)
{
	rotsprite_t *rotsprite = Z_Calloc(sizeof(rotsprite_t), PU_STATIC, NULL);
	rotsprite->angles = numangles;
	rotsprite->patches = Z_Calloc(rotsprite->angles * 2 * sizeof(void *), PU_STATIC, NULL);
	return rotsprite;
}

boolean RotatedPatch_DoRotation(rotsprite_t *rotsprite, patch_t *patch, INT32 angle, INT32 xpivot, INT32 ypivot, boolean flip)
{
	patch_t *rotated;
	UINT16 *rawdst, *rawconv;
	size_t size, scratchbytes, cachecost;
	const pictureflags_t bflip = flip ? PICFLAGS_XFLIP : 0;
	INT32 width = patch->width;
	INT32 height = patch->height;
	const INT32 leftoffset = flip ? width - patch->leftoffset : patch->leftoffset;
	const INT64 pivotx = flip ? (INT64)width - xpivot : xpivot;
	const INT64 pivoty = ypivot;
	const INT32 idx = angle + (flip ? rotsprite->angles : 0);
	INT32 minx, miny, maxx = 0, maxy = 0;

	if (angle < 1 || angle >= ROTANGLES || width <= 0 || height <= 0)
		return false;

	if (rotsprite->patches[idx])
		return true;

	if (!RotatedPatch_CacheHasRoom(1))
	{
		rotatedcacherejections++;
		return false;
	}

	const fixed_t ca = rollcosang[angle], sa = rollsinang[angle];
	const INT64 originx = -pivotx * ca + pivoty * sa;
	const INT64 originy = -pivotx * sa - pivoty * ca;
	const INT64 ux = (INT64)width * ca, uy = (INT64)width * sa;
	const INT64 vx = -(INT64)height * sa, vy = (INT64)height * ca;
	const INT64 left = (originx + min(0, ux) + min(0, vx)) >> FRACBITS;
	const INT64 top = (originy + min(0, uy) + min(0, vy)) >> FRACBITS;
	const INT64 right = (originx + max(0, ux) + max(0, vx) + FRACUNIT - 1) >> FRACBITS;
	const INT64 bottom = (originy + max(0, uy) + max(0, vy) + FRACUNIT - 1) >> FRACBITS;
	const INT32 newwidth = (INT32)(right - left), newheight = (INT32)(bottom - top);

	minx = newwidth;
	miny = newheight;
	size = (size_t)newwidth * newheight;
	if (size > (size_t)-1 / sizeof(UINT16))
	{
		rotatedcacherejections++;
		return false;
	}
	scratchbytes = size * sizeof(UINT16);
	if (RotatedPatch_CacheLimit() && scratchbytes > RotatedPatch_CacheLimit() / 2)
	{
		rotatedcacherejections++;
		return false;
	}
	rawdst = Z_Calloc(scratchbytes, PU_STATIC, NULL);

	// Map output pixel centers back into the source around the same pivot.
	const INT64 startx = pivotx * FRACUNIT + left * ca + top * sa + ((INT64)ca + sa) / 2;
	const INT64 starty = pivoty * FRACUNIT - left * sa + top * ca + ((INT64)ca - sa) / 2;
	for (INT32 dy = 0; dy < newheight; dy++)
	{
		INT64 sx = startx + (INT64)dy * sa;
		INT64 sy = starty + (INT64)dy * ca;
		UINT16 *row = rawdst + (size_t)dy * newwidth;
		for (INT32 dx = 0; dx < newwidth; dx++, sx += ca, sy -= sa)
		{
			const INT64 texx = sx >> FRACBITS, texy = sy >> FRACBITS;
			if (texx < 0 || texy < 0 || texx >= width || texy >= height)
				continue;

			const UINT8 *pixel = Picture_GetPatchPixel(patch, PICFMT_PATCH, (INT32)texx, (INT32)texy, bflip);
			if (pixel)
			{
				row[dx] = 0xFF00 | *pixel;
				minx = min(minx, dx);
				miny = min(miny, dy);
				maxx = max(maxx, dx);
				maxy = max(maxy, dy);
			}
		}
	}

	INT64 ox = leftoffset - pivotx - left;
	INT64 oy = patch->topoffset - pivoty - top;

	if (minx <= maxx && miny <= maxy)
	{
		width = maxx - minx + 1;
		height = maxy - miny + 1;

		if ((size_t)width * (size_t)height < size)
		{
			UINT16 *src, *dest;

			size = (size_t)width * (size_t)height;
			rawconv = Z_Calloc(size * sizeof(UINT16), PU_STATIC, NULL);

			src = &rawdst[((size_t)miny * (size_t)newwidth) + (size_t)minx];
			dest = rawconv;
			INT32 rows = height;

			while (rows--)
			{
				M_Memcpy(dest, src, (size_t)width * sizeof(UINT16));
				dest += width;
				src += newwidth;
			}

			ox -= minx;
			oy -= miny;

			Z_Free(rawdst);
		}
		else
			rawconv = rawdst;
	}
	else
	{

		Z_Free(rawdst);
		width = height = 1;
		size = 1;
		ox = oy = 0;
		rawconv = Z_Calloc(sizeof(UINT16), PU_STATIC, NULL);
	}

	if (width > INT16_MAX || height > INT16_MAX
		|| ox < INT16_MIN || ox > INT16_MAX || oy < INT16_MIN || oy > INT16_MAX
		|| size > ((size_t)-1 - sizeof(patch_t) - (size_t)width * sizeof(column_t)) / 5
		|| !RotatedPatch_CacheHasRoom(sizeof(patch_t) + (size_t)width * sizeof(column_t) + size * 5))
	{
		Z_Free(rawconv);
		rotatedcacherejections++;
		return false;
	}

	// make patch
	rotated = (patch_t *)Picture_Convert(PICFMT_FLAT16, rawconv, PICFMT_PATCH, 0, NULL, width, height, 0, 0, 0);
	cachecost = RotatedPatch_MemoryCost(rotated);
	if (!RotatedPatch_CacheHasRoom(cachecost))
	{
		Patch_Free(rotated);
		Z_Free(rawconv);
		rotatedcacherejections++;
		return false;
	}

	Z_ChangeTag(rotated, PU_PATCH_ROTATED);
	Z_SetUser(rotated, (void **)(&rotsprite->patches[idx]));
	Z_Free(rawconv);
	rotated->rotatedcachecost = cachecost;
	rotatedcachecost += cachecost;
	rotatedcacheentries++;
	if (rotatedcachecost > rotatedcachehighwater)
		rotatedcachehighwater = rotatedcachecost;

	rotated->leftoffset = (INT16)ox;
	rotated->topoffset = (INT16)oy;
	return true;
}
#endif
